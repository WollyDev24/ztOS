#pragma once

#include "app.h"

/* The two lists of the main pivot. Both return a scrollable column. */
Zid channel_list_servers(App* app);
Zid channel_list_chats(App* app);
