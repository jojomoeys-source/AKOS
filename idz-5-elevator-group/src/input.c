#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <limits.h>
#include <errno.h>

#include "input.h"
#include "udp_common.h"

static unsigned int simulationSeed;
static int seedWasSet = 0;

void setSimulationSeed(unsigned int seed) {
    simulationSeed = seed;
    seedWasSet = 1;
}

// Получение случайного числа между minimum и maximum
static int randomInRange(int minimum, int maximum) {
    unsigned long long range = (unsigned long long)maximum - minimum + 1;
    return minimum + (int)((unsigned int)rand() % range);
}

static int readInteger(FILE *stream, int *value) {
    char text[64];
    if (fscanf(stream, "%63s", text) != 1) {
        return 0;
    }
    char *end;
    errno = 0;
    long number = strtol(text, &end, 10);
    if (errno != 0 || text == end || *end != '\0' ||
        number < INT_MIN || number > INT_MAX) {
        return 0;
    }
    *value = (int)number;
    return 1;
}

// Чтение положительного целого числа
static int readPositiveParameter(
    FILE *stream,
    int showPrompts,
    const char *prompt,
    int *value
) {
    if (showPrompts) {
        printf("%s", prompt);
    }
    if (!readInteger(stream, value) || *value < 1) {
        printf("Error: value must be a positive integer.\n");
        return 0;
    }
    return 1;
}

// Чтение всех исходных данных для симуляции
int readSimulationData(
    SimulationData *data,
    FILE *inputStream,
    int showPrompts
) {
    SimulationConfig *config = &data->config;

    if (!readPositiveParameter(inputStream, showPrompts,
            "Enter the number of floors: ", &config->floors) ||
        config->floors < 2 || config->floors > 1000000) {
        printf("Error: the number of floors must be from 2 to 1000000.\n");
        return 0;
    }
    if (!readPositiveParameter(inputStream, showPrompts,
            "Enter the number of lifts: ", &config->liftCount) ||
        !readPositiveParameter(inputStream, showPrompts,
            "Enter the total number of people: ", &config->peopleCount)) {
        return 0;
    }

    if (config->liftCount > MAX_LIFTS || config->peopleCount > MAX_PEOPLE) {
        printf("Error: at most %d lifts and %d people are supported.\n",
               MAX_LIFTS, MAX_PEOPLE);
        return 0;
    }

    // Создаём лифты и заполняем их начальные данные
    data->lifts = malloc((size_t)config->liftCount * sizeof(Lift));
    if (data->lifts == NULL) {
        printf("Error: memory allocation failed for lifts.\n");
        return 0;
    }

    for (int i = 0; i < config->liftCount; i++) {
        int capacity;
        int initialFloor;

        if (showPrompts) {
            printf("Enter capacity and initial floor of lift %d: ", i + 1);
        }
        if (!readInteger(inputStream, &capacity) || !readInteger(inputStream, &initialFloor) ||
            capacity < 1 || capacity > MAX_PEOPLE || initialFloor < 1 ||
            initialFloor > config->floors) {
            printf("Error: invalid parameters for lift %d.\n", i + 1);
            freeSimulationData(data);
            return 0;
        }
        initializeLift(&data->lifts[i], i + 1, capacity, initialFloor);
    }

    // Диапазон нужен для случайного времени появления пассажиров
    if (showPrompts) {
        printf("Enter minimum and maximum passenger arrival interval: ");
    }
    if (!readInteger(inputStream, &config->minArrivalInterval) ||
        !readInteger(inputStream, &config->maxArrivalInterval) ||
        config->minArrivalInterval < 0 ||
        config->maxArrivalInterval < config->minArrivalInterval) {
        printf("Error: invalid passenger arrival interval range.\n");
        freeSimulationData(data);
        return 0;
    }

    // Считываем скорость и длительность всех действий
    if (!readPositiveParameter(inputStream, showPrompts,
            "Enter lift speed (floors per tick): ",
            &config->movementSpeed) ||
        !readPositiveParameter(inputStream, showPrompts,
            "Enter door opening time (ticks): ",
            &config->doorOpeningTime) ||
        !readPositiveParameter(inputStream, showPrompts,
            "Enter boarding time per passenger (ticks): ",
            &config->boardingTime) ||
        !readPositiveParameter(inputStream, showPrompts,
            "Enter unloading time per passenger (ticks): ",
            &config->unloadingTime)) {
        freeSimulationData(data);
        return 0;
    }

    if (showPrompts) {
        printf("Enter dispatch strategy (1 - nearest idle, "
               "2 - on-the-way then nearest idle): ");
    }
    int strategy;
    if (!readInteger(inputStream, &strategy) ||
        (strategy != STRATEGY_NEAREST_IDLE &&
         strategy != STRATEGY_ON_THE_WAY)) {
        printf("Error: dispatch strategy must be 1 or 2.\n");
        freeSimulationData(data);
        return 0;
    }
    config->strategy = (DispatchStrategy)strategy;

    if (showPrompts) {
        printf("Enter work period in ticks (0 - until all are delivered): ");
    }
    if (!readInteger(inputStream, &config->workPeriod) ||
        config->workPeriod < 0) {
        printf("Error: work period cannot be negative.\n");
        freeSimulationData(data);
        return 0;
    }

    // Создаём пассажиров и постепенно накапливаем время их появления
    data->people = malloc((size_t)config->peopleCount * sizeof(Person));
    if (data->people == NULL) {
        printf("Error: memory allocation failed for people.\n");
        freeSimulationData(data);
        return 0;
    }

    srand(seedWasSet ? simulationSeed : (unsigned int)time(NULL));
    int arrivalTime = 0;
    for (int i = 0; i < config->peopleCount; i++) {
        int startFloor;
        int targetFloor;

        if (showPrompts) {
            printf("Enter start and target floor for person %d: ", i + 1);
        }
        if (!readInteger(inputStream, &startFloor) || !readInteger(inputStream, &targetFloor) ||
            startFloor < 1 || startFloor > config->floors ||
            targetFloor < 1 || targetFloor > config->floors ||
            startFloor == targetFloor) {
            printf("Error: invalid route for person %d.\n", i + 1);
            freeSimulationData(data);
            return 0;
        }

        int interval = randomInRange(
            config->minArrivalInterval,
            config->maxArrivalInterval
        );
        if (arrivalTime > INT_MAX - interval) {
            printf("Error: passenger arrival time is too large.\n");
            freeSimulationData(data);
            return 0;
        }
        arrivalTime += interval;
        initializePerson(&data->people[i], i + 1, startFloor,
                         targetFloor, arrivalTime);
    }

    return 1;
}

// Освобождение памяти, выделенной под лифты и пассажиров
void freeSimulationData(SimulationData *data) {
    free(data->people);
    free(data->lifts);
    data->people = NULL;
    data->lifts = NULL;
}
