#pragma once

#include <pthread.h>

struct CurlModuleUnloadGate
{
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    bool resolverEntered {false};
    bool resolverReleased {false};
    bool resolverReturned {false};
    bool responseReceived {false};
    int responseResult {-1};
};
