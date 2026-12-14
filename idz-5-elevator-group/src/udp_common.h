#ifndef UDP_COMMON_H
#define UDP_COMMON_H

#include <stddef.h>
#include <sys/socket.h>

#define UDP_MESSAGE_SIZE 1200
#define MAX_PEOPLE 512
#define MAX_LIFTS 64
#define MAX_CLIENTS 128
#define EVENT_HISTORY_SIZE 4096
#define CLIENT_LEASE_MS 3000

typedef unsigned long long SessionId;

long long monotonicMilliseconds(void);
SessionId createSessionId(void);
int openUdpSocket(const char *host, const char *port, int server);
int sendUdpMessage(int descriptor, const struct sockaddr *address,
                   socklen_t addressLength, const char *format, ...);
int sameUdpAddress(const struct sockaddr_storage *first,
                   const struct sockaddr_storage *second);

#endif
