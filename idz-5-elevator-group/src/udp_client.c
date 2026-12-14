#define _POSIX_C_SOURCE 200809L

#include "udp_client.h"

#include "interruption.h"
#include "logger.h"
#include "options.h"
#include "person.h"
#include "udp_common.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    unsigned long long sequence;
    char text[UDP_MESSAGE_SIZE];
} PendingEvent;

static const char *personStateName(int state) {
    switch (state) {
        case PERSON_NOT_ARRIVED: return "not arrived yet";
        case PERSON_WAITING: return "waiting on the floor";
        case PERSON_IN_LIFT: return "inside the lift";
        case PERSON_DELIVERED: return "delivered";
        default: return "unknown";
    }
}

int runUdpClient(int argumentCount, char **argumentValues, int monitor) {
    ProgramOptions options;
    int parsed = parseProgramOptions(argumentCount, argumentValues, &options, 0, monitor);
    if (parsed <= 0) {
        return parsed == 0 ? 0 : 1;
    }
    int descriptor = openUdpSocket(options.hostAddress, options.port, 0);
    if (descriptor == -1 || !setupInterruptHandler()) {
        perror("UDP client socket");
        if (descriptor >= 0) {
            close(descriptor);
        }
        return 1;
    }

    SessionId token = createSessionId(), session = 0;
    unsigned long long receivedEvent = 0;
    PendingEvent pendingEvents[64] = {0};
    int peopleCount = 0;
    int knownState[MAX_PEOPLE], knownLift[MAX_PEOPLE], knownTime[MAX_PEOPLE];
    for (int i = 0; i < MAX_PEOPLE; i++) {
        knownState[i] = knownLift[i] = knownTime[i] = -1;
    }
    long long nextHeartbeat = 0;
    long long lastResponse = monotonicMilliseconds();
    long long finishAt = 0;
    int failed = 0;

    while (!isInterruptRequested()) {
        long long now = monotonicMilliseconds();
        if (finishAt > 0 && now >= finishAt) {
            break;
        }
        if (now - lastResponse >= options.timeoutMilliseconds) {
            logEvent("Server response timeout.\n");
            failed = 1;
            break;
        }
        if (now >= nextHeartbeat) {
            (void)sendUdpMessage(descriptor, NULL, 0, "HELLO %llx %c %d\n",
                token, monitor ? 'M' : 'P', monitor ? 0 : options.personId);
            if (session != 0 && monitor) {
                (void)sendUdpMessage(descriptor, NULL, 0, "ACK %llx %llx %llu\n",
                                     session, token, receivedEvent);
            } else if (session != 0 && finishAt == 0) {
                int first = options.personId == 0 ? 1 : options.personId;
                int last = options.personId == 0 ? peopleCount : first;
                for (int id = first; id <= last; id++) {
                    (void)sendUdpMessage(descriptor, NULL, 0, "CALL %llx %llx %d\n",
                                         session, token, id);
                }
            }
            nextHeartbeat = now + 250;
        }

        struct pollfd pollDescriptor = {.fd = descriptor, .events = POLLIN};
        int ready = poll(&pollDescriptor, 1, 25);
        if (ready == -1 && errno != EINTR) {
            failed = 1;
            break;
        }
        if (ready <= 0) {
            continue;
        }
        char message[UDP_MESSAGE_SIZE + 1];
        ssize_t length = recv(descriptor, message, sizeof(message) - 1, 0);
        if (length <= 0 || length >= UDP_MESSAGE_SIZE ||
            memchr(message, '\0', (size_t)length) != NULL) {
            continue;
        }
        message[length] = '\0';
        SessionId packetToken = 0, packetSession = 0;
        int count, currentTime, consumed = 0;
        if (sscanf(message, "WELCOME %llx %llx %d %d %n", &packetToken,
                   &packetSession, &count, &currentTime, &consumed) == 4 &&
            message[consumed] == '\0' && packetToken == token &&
            packetSession != 0 && count > 0 && count <= MAX_PEOPLE) {
            if (session == 0) {
                session = packetSession;
                peopleCount = count;
                logEvent("Connected to UDP server %s:%s.\n",
                         options.hostAddress, options.port);
                if (!monitor) {
                    nextHeartbeat = 0;
                }
            } else if (session != packetSession) {
                logEvent("Server session changed. Restart the client.\n");
                failed = 1;
                break;
            }
            lastResponse = monotonicMilliseconds();
            continue;
        }
        consumed = 0;
        if (sscanf(message, "ERROR %llx %n", &packetToken, &consumed) == 1 &&
            packetToken == token && consumed > 0) {
            logEvent("Server error: %s", message + consumed);
            failed = 1;
            break;
        }

        char command[16];
        consumed = 0;
        if (sscanf(message, "%15s %llx %llx %n", command, &packetSession,
                   &packetToken, &consumed) != 3 || session == 0 ||
            packetSession != session || packetToken != token) {
            continue;
        }
        lastResponse = monotonicMilliseconds();
        unsigned long long sequence;
        int end = 0;
        if (monitor && strcmp(command, "EVENT") == 0) {
            if (sscanf(message + consumed, "%llu %n", &sequence, &end) != 1 || end == 0) {
                continue;
            }
            // Сохраняем пакеты, пришедшие раньше пропущенного события.
            if (sequence > receivedEvent && sequence - receivedEvent <= 64) {
                PendingEvent *event = &pendingEvents[sequence % 64];
                event->sequence = sequence;
                snprintf(event->text, sizeof(event->text), "%s", message + consumed + end);
                while (pendingEvents[(receivedEvent + 1) % 64].sequence == receivedEvent + 1) {
                    PendingEvent *next = &pendingEvents[(receivedEvent + 1) % 64];
                    logEvent("%s", next->text);
                    receivedEvent++;
                    next->sequence = 0;
                }
            }
            (void)sendUdpMessage(descriptor, NULL, 0, "ACK %llx %llx %llu\n",
                                 session, token, receivedEvent);
        } else if (monitor && strcmp(command, "RESET") == 0) {
            if (sscanf(message + consumed, "%llu %n", &sequence, &end) == 1 &&
                message[consumed + end] == '\0' && sequence > receivedEvent + 1) {
                logEvent("[Observer] Earlier events are outside the server history; "
                         "resuming at event %llu.\n", sequence);
                receivedEvent = sequence - 1;
            }
        } else if (!monitor && strcmp(command, "STATUS") == 0) {
            int id, state, lift, start, target, arrival;
            if (sscanf(message + consumed, "%d %d %d %d %d %d %d %n",
                &id, &state, &lift, &currentTime, &start, &target, &arrival, &end) != 7 ||
                message[consumed + end] != '\0' || id < 1 || id > peopleCount ||
                (options.personId != 0 && options.personId != id) ||
                state < PERSON_NOT_ARRIVED || state > PERSON_DELIVERED ||
                state < knownState[id - 1] ||
                currentTime < knownTime[id - 1]) {
                continue;
            }
            if (knownState[id - 1] != state || knownLift[id - 1] != lift) {
                logEvent("[Time %d] Person %d: floor %d -> %d, %s, lift %d, arrival %d.\n",
                    currentTime, id, start, target, personStateName(state), lift, arrival);
                knownState[id - 1] = state;
                knownLift[id - 1] = lift;
            }
            knownTime[id - 1] = currentTime;
        } else if (strcmp(command, "STOP") == 0) {
            if (sscanf(message + consumed, "%llu %n", &sequence, &end) != 1 ||
                message[consumed + end] != '\0') {
                continue;
            }
            if (monitor) {
                (void)sendUdpMessage(descriptor, NULL, 0, "ACK %llx %llx %llu\n",
                                     session, token, receivedEvent);
            }
            if (!monitor || receivedEvent >= sequence) {
                (void)sendUdpMessage(descriptor, NULL, 0, "DONE %llx %llx\n", session, token);
                if (finishAt == 0) {
                    logEvent("[Client] Server stopped.\n");
                    finishAt = monotonicMilliseconds() + 500;
                }
            }
        }
    }
    if (session != 0 && finishAt == 0) {
        (void)sendUdpMessage(descriptor, NULL, 0, "BYE %llx %llx\n", session, token);
    }
    close(descriptor);
    return failed ? 1 : 0;
}
