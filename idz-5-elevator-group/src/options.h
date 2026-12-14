#ifndef OPTIONS_H
#define OPTIONS_H

typedef struct {
    const char *configPath;
    const char *logPath;
    const char *hostAddress;
    const char *port;
    int tickMilliseconds;
    int startDelay;
    int timeoutMilliseconds;
    int personId;
    int seed;
} ProgramOptions;

int parseProgramOptions(int count, char **values, ProgramOptions *options,
                        int server, int monitor);

#endif
