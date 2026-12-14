#include "options.h"
#include "udp_common.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int parseNumber(const char *text, int minimum, int maximum, int *value) {
    char *end;
    errno = 0;
    long number = strtol(text, &end, 10);
    if (errno != 0 || text == end || *end != '\0' ||
        number < minimum || number > maximum) {
        return 0;
    }
    *value = (int)number;
    return 1;
}

int parseProgramOptions(int count, char **values, ProgramOptions *options,
                        int server, int monitor) {
    *options = (ProgramOptions){
        .logPath = "elevator.log", .hostAddress = "127.0.0.1", .port = "5050",
        .tickMilliseconds = 50, .startDelay = 3000,
        .timeoutMilliseconds = 60000, .personId = -1, .seed = -1
    };
    for (int i = 1; i < count; i++) {
        const char *key = values[i];
        if (strcmp(key, "--help") == 0) {
            printf("Usage: %s --host IP --port PORT", values[0]);
            if (server) {
                printf(" [--config FILE] [--log FILE] [--tick-ms N]\n"
                       "       [--start-delay N] [--timeout-ms N] [--seed N]\n");
            } else {
                printf("%s [--timeout-ms N]\n",
                       monitor ? "" : " (--person ID | --all)");
            }
            printf("Defaults: 127.0.0.1:5050, timeout 60000 ms.\n");
            return 0;
        }
        if (!server && !monitor && strcmp(key, "--all") == 0) {
            if (options->personId != -1) {
                goto invalid;
            }
            options->personId = 0;
            continue;
        }
        if (i + 1 >= count) {
            goto invalid;
        }
        const char *value = values[++i];
        if (strcmp(key, "--host") == 0) {
            options->hostAddress = value;
        } else if (strcmp(key, "--port") == 0) {
            int port;
            if (!parseNumber(value, 1, 65535, &port)) {
                goto invalid;
            }
            options->port = value;
        } else if (strcmp(key, "--timeout-ms") == 0) {
            if (!parseNumber(value, 1000, 3600000, &options->timeoutMilliseconds)) {
                goto invalid;
            }
        } else if (server && strcmp(key, "--config") == 0) {
            options->configPath = value;
        } else if (server && strcmp(key, "--log") == 0) {
            options->logPath = value;
        } else if (server && strcmp(key, "--tick-ms") == 0) {
            if (!parseNumber(value, 1, 10000, &options->tickMilliseconds)) {
                goto invalid;
            }
        } else if (server && strcmp(key, "--start-delay") == 0) {
            if (!parseNumber(value, 0, 60000, &options->startDelay)) {
                goto invalid;
            }
        } else if (server && strcmp(key, "--seed") == 0) {
            if (!parseNumber(value, 0, 2147483647, &options->seed)) {
                goto invalid;
            }
        } else if (!server && !monitor && strcmp(key, "--person") == 0) {
            if (options->personId != -1 ||
                !parseNumber(value, 1, MAX_PEOPLE, &options->personId)) {
                goto invalid;
            }
        } else {
            goto invalid;
        }
    }
    if (!server && !monitor && options->personId == -1) {
        fprintf(stderr, "Choose --person ID or --all.\n");
        return -1;
    }
    return 1;

invalid:
    fprintf(stderr, "Invalid command line. Use --help.\n");
    return -1;
}
