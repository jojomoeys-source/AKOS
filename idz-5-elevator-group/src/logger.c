#define _POSIX_C_SOURCE 200809L

#include "logger.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

static int logFileDescriptor = -1;
static EventSink eventSink = NULL;

int openLog(const char *filePath) {
    logFileDescriptor = open(filePath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (logFileDescriptor == -1) {
        perror("Error opening log file");
        return 0;
    }
    return 1;
}

static void writeMessage(int descriptor, const char *message, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        ssize_t count = write(descriptor, message + offset, length - offset);
        if (count == -1 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            break;
        }
        offset += (size_t)count;
    }
}

void logEvent(const char *format, ...) {
    char message[2048];
    va_list arguments;
    va_start(arguments, format);
    int count = vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    if (count < 0) {
        return;
    }
    size_t length = (size_t)count < sizeof(message)
        ? (size_t)count : sizeof(message) - 1;
    writeMessage(STDOUT_FILENO, message, length);
    if (logFileDescriptor != -1) {
        writeMessage(logFileDescriptor, message, length);
    }
    if (eventSink != NULL) {
        eventSink(message, length);
    }
}

void setEventSink(EventSink sink) {
    eventSink = sink;
}

void closeLog(void) {
    if (logFileDescriptor != -1) {
        close(logFileDescriptor);
        logFileDescriptor = -1;
    }
}
