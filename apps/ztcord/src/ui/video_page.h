#pragma once

#include "app.h"

Zid page_video(Zid frame, void* parameter);
Zid video_page_content(App* app);
void video_page_tick(App* app, float delta_ms);
