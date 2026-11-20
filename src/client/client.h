#ifndef CLIENT_H
#define CLIENT_H

#include "protocol/messages.h"


class Client {
private:
    int client_id;
    // current sequence number
    // list of channels
    backchannel::store::Value value;

public:
    // append function
    // get function
};


#endif