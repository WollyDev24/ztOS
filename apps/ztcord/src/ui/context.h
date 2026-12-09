#pragma once

#include "app.h"

/* One menu for the whole app: showing another one replaces it. */
void context_show_message(App* app, Zid anchor, Message* message);
void context_show_attachment(App* app, Zid anchor, Message* message, Attachment* attachment);
void context_close(App* app);
