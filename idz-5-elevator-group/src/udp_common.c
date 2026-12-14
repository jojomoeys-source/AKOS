#define _POSIX_C_SOURCE 200809L

#include "udp_common.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

long long monotonicMilliseconds(void) {
    struct timespec value;
    if (clock_gettime(CLOCK_MONOTONIC, &value) == -1) {
        return 0;
    }
    return (long long)value.tv_sec * 1000 + value.tv_nsec / 1000000;
}

SessionId createSessionId(void) {
    SessionId result = 0;
    int descriptor = open("/dev/urandom", O_RDONLY);
    if (descriptor >= 0) {
        ssize_t count = read(descriptor, &result, sizeof(result));
        close(descriptor);
        if (count == sizeof(result) && result != 0) {
            return result;
        }
    }
    return ((SessionId)time(NULL) << 32) ^
        ((SessionId)getpid() << 16) ^ (SessionId)monotonicMilliseconds();
}

int openUdpSocket(const char *host, const char *port, int server) {
    struct addrinfo hints = {0};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_NUMERICSERV | (server ? AI_PASSIVE : 0);
    struct addrinfo *addresses = NULL;
    int error = getaddrinfo(host, port, &hints, &addresses);
    if (error != 0) {
        fprintf(stderr, "UDP address: %s\n", gai_strerror(error));
        return -1;
    }

    int descriptor = -1;
    for (struct addrinfo *entry = addresses; entry != NULL; entry = entry->ai_next) {
        descriptor = socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (descriptor == -1) {
            continue;
        }
        int result = server
            ? bind(descriptor, entry->ai_addr, entry->ai_addrlen)
            : connect(descriptor, entry->ai_addr, entry->ai_addrlen);
        int flags = fcntl(descriptor, F_GETFL, 0);
        if (result == 0 && flags != -1 &&
            fcntl(descriptor, F_SETFL, flags | O_NONBLOCK) != -1) {
            break;
        }
        close(descriptor);
        descriptor = -1;
    }
    freeaddrinfo(addresses);
    return descriptor;
}

int sendUdpMessage(int descriptor, const struct sockaddr *address,
                   socklen_t addressLength, const char *format, ...) {
    char message[UDP_MESSAGE_SIZE];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    if (length < 0 || (size_t)length >= sizeof(message)) {
        return -1;
    }
    ssize_t sent;
    do {
        sent = address == NULL
            ? send(descriptor, message, (size_t)length, 0)
            : sendto(descriptor, message, (size_t)length, 0,
                     address, addressLength);
    } while (sent == -1 && errno == EINTR);
    return sent == length ? 0 : -1;
}

int sameUdpAddress(const struct sockaddr_storage *first,
                   const struct sockaddr_storage *second) {
    const struct sockaddr_in *a = (const struct sockaddr_in *)first;
    const struct sockaddr_in *b = (const struct sockaddr_in *)second;
    return a->sin_family == b->sin_family && a->sin_port == b->sin_port &&
        a->sin_addr.s_addr == b->sin_addr.s_addr;
}
