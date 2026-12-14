#ifndef LOGGER_H
#define LOGGER_H

#include <stddef.h>

typedef void (*EventSink)(const char *message, size_t length);

int openLog(const char *filePath);
void logEvent(const char *format, ...);
void setEventSink(EventSink sink);
void closeLog(void);

#endif
