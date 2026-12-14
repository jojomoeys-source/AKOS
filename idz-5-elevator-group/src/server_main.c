#define _POSIX_C_SOURCE 200809L

#include "actions.h"
#include "dispatcher.h"
#include "input.h"
#include "interruption.h"
#include "logger.h"
#include "options.h"
#include "service.h"
#include "statistics.h"
#include "udp_common.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    int active;
    char role;
    int personId;
    SessionId token;
    struct sockaddr_storage address;
    socklen_t addressLength;
    long long lastSeen;
    unsigned long long acknowledgedEvent;
    int finished;
} UdpClient;

typedef struct {
    unsigned long long sequence;
    char text[1000];
} StoredEvent;

static StoredEvent history[EVENT_HISTORY_SIZE];
static unsigned long long eventCount = 0;

// Номер события позволяет наблюдателю запросить потерянную датаграмму.
static void storeEvent(const char *message, size_t length) {
    while (length > 0) {
        size_t part = length < sizeof(history[0].text) - 1
            ? length : sizeof(history[0].text) - 1;
        unsigned long long sequence = ++eventCount;
        StoredEvent *event = &history[sequence % EVENT_HISTORY_SIZE];
        event->sequence = sequence;
        memcpy(event->text, message, part);
        event->text[part] = '\0';
        message += part;
        length -= part;
    }
}

static unsigned long long firstStoredEvent(void) {
    return eventCount < EVENT_HISTORY_SIZE ? 1 : eventCount - EVENT_HISTORY_SIZE + 1;
}

static void printCurrentState(const SimulationData *data, int currentTime) {
    static const char *liftStates[] = {
        "idle", "moving", "opening doors", "unloading", "boarding", "doors open"
    };
    static const char *personStates[] = {
        "not arrived", "waiting on the floor", "inside the lift", "delivered"
    };
    logEvent("[Time %d] Current building state: %d floors, %d lifts, %d people.\n",
             currentTime, data->config.floors, data->config.liftCount,
             data->config.peopleCount);
    for (int i = 0; i < data->config.liftCount; i++) {
        const Lift *lift = &data->lifts[i];
        logEvent("Lift %d: floor %d, target %d, %s, inside %d/%d.\n",
                 lift->id, lift->currentFloor, lift->targetFloor,
                 liftStates[lift->state], lift->peopleInside, lift->capacity);
    }
    for (int i = 0; i < data->config.peopleCount; i++) {
        const Person *person = &data->people[i];
        logEvent("Person %d: floor %d -> %d, %s, lift %d, arrival %d.\n",
                 person->id, person->startFloor, person->targetFloor,
                 personStates[person->state], person->assignedLift, person->arrivalTime);
    }
}

static void sendPersonStatus(int descriptor, const UdpClient *client,
                             SessionId session, const Person *person,
                             int currentTime) {
    (void)sendUdpMessage(descriptor, (const struct sockaddr *)&client->address,
        client->addressLength, "STATUS %llx %llx %d %d %d %d %d %d %d\n",
        session, client->token, person->id, person->state, person->assignedLift,
        currentTime, person->startFloor, person->targetFloor, person->arrivalTime);
}

static UdpClient *findClient(UdpClient clients[], SessionId token,
                             const struct sockaddr_storage *address) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active && clients[i].token == token &&
            sameUdpAddress(&clients[i].address, address)) {
            return &clients[i];
        }
    }
    return NULL;
}

static void receiveMessages(int descriptor, UdpClient clients[],
                             SessionId session, SimulationData *data,
                             unsigned char requested[], int currentTime,
                             int stopping, long long *lastRequestTime) {
    // Ограничение пакетов за проход оставляет время на работу лифтов.
    for (int batch = 0; batch < 64; batch++) {
        char message[UDP_MESSAGE_SIZE + 1];
        struct sockaddr_storage address;
        socklen_t addressLength = sizeof(address);
        ssize_t length = recvfrom(descriptor, message, sizeof(message) - 1, 0,
            (struct sockaddr *)&address, &addressLength);
        if (length < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        if (length == 0 || length >= UDP_MESSAGE_SIZE ||
            memchr(message, '\0', (size_t)length) != NULL) {
            continue;
        }
        message[length] = '\0';
        SessionId token = 0, packetSession = 0;
        char role;
        int personId;
        int consumed = 0;
        if (sscanf(message, "HELLO %llx %c %d %n", &token, &role,
                   &personId, &consumed) == 3 && message[consumed] == '\0') {
            if (token == 0 || (role != 'M' && role != 'P') || personId < 0 ||
                personId > data->config.peopleCount || (role == 'M' && personId != 0)) {
                (void)sendUdpMessage(descriptor, (struct sockaddr *)&address,
                    addressLength, "ERROR %llx Invalid client role or person ID.\n", token);
                continue;
            }
            UdpClient *client = findClient(clients, token, &address);
            if (client == NULL && !stopping) {
                for (int i = 0; i < MAX_CLIENTS; i++) {
                    if (!clients[i].active) {
                        client = &clients[i];
                        *client = (UdpClient){.active = 1, .role = role,
                            .personId = personId, .token = token, .address = address,
                            .addressLength = addressLength};
                        logEvent("[UDP] %s client registered, person ID %d.\n",
                                 role == 'M' ? "Observer" : "Passenger", personId);
                        if (role == 'M') {
                            printCurrentState(data, currentTime);
                        }
                        client->acknowledgedEvent = firstStoredEvent() - 1;
                        break;
                    }
                }
            }
            if (client == NULL) {
                (void)sendUdpMessage(descriptor, (struct sockaddr *)&address,
                    addressLength, "ERROR %llx Server unavailable or client limit reached.\n",
                    token);
                continue;
            }
            if (client->role != role || client->personId != personId) {
                continue;
            }
            client->lastSeen = monotonicMilliseconds();
            (void)sendUdpMessage(descriptor, (struct sockaddr *)&address,
                addressLength, "WELCOME %llx %llx %d %d\n", token, session,
                data->config.peopleCount, currentTime);
            if (role == 'M') {
                (void)sendUdpMessage(descriptor, (struct sockaddr *)&address,
                    addressLength, "RESET %llx %llx %llu\n", session, token,
                    client->acknowledgedEvent + 1);
            }
            continue;
        }

        char command[16];
        consumed = 0;
        if (sscanf(message, "%15s %llx %llx %n", command, &packetSession,
                   &token, &consumed) != 3 || packetSession != session) {
            continue;
        }
        UdpClient *client = findClient(clients, token, &address);
        if (client == NULL) {
            continue;
        }
        client->lastSeen = monotonicMilliseconds();
        if (strcmp(command, "CALL") == 0 && client->role == 'P') {
            int end = 0;
            if (sscanf(message + consumed, "%d %n", &personId, &end) != 1 ||
                message[consumed + end] != '\0' || personId < 1 ||
                personId > data->config.peopleCount ||
                (client->personId != 0 && personId != client->personId)) {
                continue;
            }
            if (!requested[personId - 1] && !stopping) {
                requested[personId - 1] = 1;
                *lastRequestTime = monotonicMilliseconds();
                logEvent("[Time %d] Request from person %d accepted over UDP.\n",
                         currentTime, personId);
            }
            sendPersonStatus(descriptor, client, session,
                             &data->people[personId - 1], currentTime);
        } else if (strcmp(command, "ACK") == 0 && client->role == 'M') {
            unsigned long long sequence;
            int end = 0;
            if (sscanf(message + consumed, "%llu %n", &sequence, &end) == 1 &&
                message[consumed + end] == '\0' && sequence <= eventCount &&
                sequence > client->acknowledgedEvent) {
                client->acknowledgedEvent = sequence;
            }
        } else if (strcmp(command, "DONE") == 0 && stopping &&
                   message[consumed] == '\0') {
            if (client->role == 'P' || client->acknowledgedEvent == eventCount) {
                client->finished = 1;
            }
        } else if (strcmp(command, "BYE") == 0 && message[consumed] == '\0') {
            client->active = 0;
        }
    }
}

static void sendClientUpdates(int descriptor, UdpClient clients[], SessionId session,
                              SimulationData *data, int currentTime, int stopping) {
    long long now = monotonicMilliseconds();
    for (int i = 0; i < MAX_CLIENTS; i++) {
        UdpClient *client = &clients[i];
        if (!client->active || client->finished) {
            continue;
        }
        if (!stopping && now - client->lastSeen > CLIENT_LEASE_MS) {
            client->active = 0;
            logEvent("[UDP] Client lease expired; accepted requests are retained.\n");
            continue;
        }
        if (client->role == 'M') {
            unsigned long long first = firstStoredEvent();
            if (client->acknowledgedEvent + 1 < first) {
                if (!stopping) {
                    printCurrentState(data, currentTime);
                }
                first = firstStoredEvent();
                client->acknowledgedEvent = first - 1;
            }
            (void)sendUdpMessage(descriptor, (struct sockaddr *)&client->address,
                client->addressLength, "RESET %llx %llx %llu\n", session,
                client->token, client->acknowledgedEvent + 1);
            unsigned long long last = client->acknowledgedEvent + 32;
            if (last > eventCount) {
                last = eventCount;
            }
            for (unsigned long long sequence = client->acknowledgedEvent + 1;
                 sequence <= last; sequence++) {
                StoredEvent *event = &history[sequence % EVENT_HISTORY_SIZE];
                (void)sendUdpMessage(descriptor, (struct sockaddr *)&client->address,
                    client->addressLength, "EVENT %llx %llx %llu %s", session,
                    client->token, event->sequence, event->text);
            }
        } else if (stopping) {
            int first = client->personId == 0 ? 1 : client->personId;
            int last = client->personId == 0 ? data->config.peopleCount : first;
            for (int id = first; id <= last; id++) {
                sendPersonStatus(descriptor, client, session, &data->people[id - 1],
                                 currentTime);
            }
        }
        if (stopping) {
            (void)sendUdpMessage(descriptor, (struct sockaddr *)&client->address,
                client->addressLength, "STOP %llx %llx %llu\n",
                session, client->token, eventCount);
        }
    }
}

static void simulateTick(SimulationData *data, const unsigned char requested[],
                          int currentTime) {
    SimulationConfig *config = &data->config;
    if (currentTime > 0) {
        advanceTimedLiftActions(data->lifts, config->liftCount, data->people,
                                config->peopleCount, currentTime);
        for (int step = 0; step < config->movementSpeed; step++) {
            int movingLifts = 0;
            for (int i = 0; i < config->liftCount; i++) {
                movingLifts += data->lifts[i].state == LIFT_MOVING;
            }
            if (movingLifts == 0 || isInterruptRequested()) {
                break;
            }
            moveLifts(data->lifts, config->liftCount, currentTime);
            checkStopsAtCurrentFloor(data->lifts, config->liftCount, data->people,
                config->peopleCount, currentTime, config->doorOpeningTime);
        }
    }
    for (int i = 0; i < config->peopleCount; i++) {
        Person *person = &data->people[i];
        if (requested[i] && person->state == PERSON_NOT_ARRIVED &&
            person->arrivalTime <= currentTime) {
            person->state = PERSON_WAITING;
            logEvent("[Time %d] Person %d appeared on floor %d and wants to go to floor %d.\n",
                     currentTime, person->id, person->startFloor, person->targetFloor);
            logEvent("[Time %d] Call %d was registered: floor %d, direction %s.\n",
                     currentTime, person->id, person->startFloor,
                     person->targetFloor > person->startFloor ? "up" : "down");
        }
    }
    assignLiftsToWaitingPeople(data->lifts, config->liftCount, data->people,
        config->peopleCount, currentTime, config->strategy, config->doorOpeningTime);
    serviceLiftsAtCurrentFloor(data->lifts, config->liftCount, data->people,
                               config->peopleCount, currentTime, config);
}

static int runUdpServer(int descriptor, SimulationData *data,
                         const ProgramOptions *options) {
    UdpClient clients[MAX_CLIENTS] = {0};
    unsigned char requested[MAX_PEOPLE] = {0};
    SessionId session = createSessionId();
    int currentTime = 0, stopping = 0, failed = 0;
    long long now = monotonicMilliseconds();
    long long nextTick = now + options->startDelay;
    long long lastRequestTime = now;
    long long nextUpdate = now;
    long long shutdownDeadline = 0;
    setEventSink(storeEvent);
    logEvent("UDP server listening at %s:%s. Session %llx.\n",
             options->hostAddress, options->port, session);

    for (;;) {
        struct pollfd pollDescriptor = {.fd = descriptor, .events = POLLIN};
        int result = poll(&pollDescriptor, 1, 10);
        if (result == -1 && errno != EINTR) {
            failed = 1;
            break;
        }
        receiveMessages(descriptor, clients, session, data, requested,
                         currentTime, stopping, &lastRequestTime);
        now = monotonicMilliseconds();
        if (!stopping && isInterruptRequested()) {
            logEvent("\n[Time %d] Simulation interrupted by user.\n", currentTime);
            stopping = 1;
        }
        if (!stopping && now >= nextTick) {
            simulateTick(data, requested, currentTime);
            if (allPeopleDelivered(data->people, data->config.peopleCount)) {
                logEvent("[Time %d] Simulation finished. All people delivered.\n", currentTime);
                stopping = 1;
            } else if (data->config.workPeriod > 0 &&
                       currentTime + 1 >= data->config.workPeriod) {
                currentTime++;
                logEvent("[Time %d] Configured work period finished.\n", currentTime);
                stopping = 1;
            } else {
                int activeRequest = 0;
                for (int i = 0; i < data->config.peopleCount; i++) {
                    activeRequest |= requested[i] &&
                        data->people[i].state != PERSON_DELIVERED;
                }
                if (activeRequest) {
                    lastRequestTime = now;
                } else if (now - lastRequestTime >= options->timeoutMilliseconds) {
                    logEvent("[Time %d] Timed out waiting for passenger requests.\n", currentTime);
                    failed = stopping = 1;
                }
                if (currentTime == INT_MAX - 1) {
                    logEvent("Model time limit reached.\n");
                    failed = stopping = 1;
                } else {
                    currentTime++;
                }
            }
            nextTick = now + options->tickMilliseconds;
        }
        if (stopping && shutdownDeadline == 0) {
            printSimulationSummary(data->people, data->config.peopleCount,
                data->lifts, data->config.liftCount, currentTime);
            logEvent("[Server] Simulation finished; UDP clients are stopping.\n");
            shutdownDeadline = now + 10000;
            nextUpdate = 0;
        }
        if (now >= nextUpdate) {
            sendClientUpdates(descriptor, clients, session, data, currentTime, stopping);
            nextUpdate = now + 40;
        }
        if (stopping) {
            int remaining = 0;
            for (int i = 0; i < MAX_CLIENTS; i++) {
                remaining += clients[i].active && !clients[i].finished;
            }
            if (remaining == 0 || now >= shutdownDeadline) {
                break;
            }
        }
    }
    setEventSink(NULL);
    return failed ? 1 : 0;
}

int main(int argumentCount, char **argumentValues) {
    ProgramOptions options;
    int parsed = parseProgramOptions(argumentCount, argumentValues, &options, 1, 0);
    if (parsed <= 0) {
        return parsed == 0 ? 0 : 1;
    }
    if (options.seed >= 0) {
        setSimulationSeed((unsigned int)options.seed);
    }
    SimulationData data = {0};
    FILE *input = options.configPath == NULL ? stdin : fopen(options.configPath, "r");
    if (input == NULL) {
        perror("Configuration file");
        return 1;
    }
    int valid = readSimulationData(&data, input, input == stdin);
    if (input != stdin) {
        fclose(input);
    }
    if (!valid) {
        freeSimulationData(&data);
        return 1;
    }
    int descriptor = openUdpSocket(options.hostAddress, options.port, 1);
    if (descriptor == -1 || !setupInterruptHandler() || !openLog(options.logPath)) {
        if (descriptor == -1) {
            perror("UDP server socket");
        } else {
            close(descriptor);
        }
        freeSimulationData(&data);
        return 1;
    }
    int result = runUdpServer(descriptor, &data, &options);
    close(descriptor);
    freeSimulationData(&data);
    closeLog();
    return result;
}
