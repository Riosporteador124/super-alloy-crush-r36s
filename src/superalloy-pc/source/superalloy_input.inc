/* Included after the runtime SDL controller polling loop on the main thread. */
static pthread_mutex_t mc_pad_lock = PTHREAD_MUTEX_INITIALIZER;
static MaidenCopsPad mc_published[SUPERALLOY_PADS];

static uint32_t sa_button(int key)
{
    switch (key) {
    case UP_KEYCODE_BUTTON_A: return 1u << 0;
    case UP_KEYCODE_BUTTON_B: return 1u << 1;
    case UP_KEYCODE_BUTTON_X: return 1u << 2;
    case UP_KEYCODE_BUTTON_Y: return 1u << 3;
    case UP_KEYCODE_BUTTON_L1: return 1u << 4;
    case UP_KEYCODE_BUTTON_R1: return 1u << 5;
    case UP_KEYCODE_BUTTON_L2: return 1u << 6;
    case UP_KEYCODE_BUTTON_R2: return 1u << 7;
    case UP_KEYCODE_BUTTON_START: return 1u << 8;
    case UP_KEYCODE_BUTTON_SELECT: return 1u << 9;
    case UP_KEYCODE_BUTTON_THUMBL: return 1u << 10;
    case UP_KEYCODE_DPAD_UP: return 1u << 12;
    case UP_KEYCODE_DPAD_DOWN: return 1u << 13;
    case UP_KEYCODE_DPAD_LEFT: return 1u << 14;
    case UP_KEYCODE_DPAD_RIGHT: return 1u << 15;
    default: return 0;
    }
}

static void mc_publish_input(void)
{
    MaidenCopsPad next[SUPERALLOY_PADS] = {{0}};
    for (unsigned i = 0; i < SUPERALLOY_PADS; ++i) {
        const struct pad *pad = &pads[i];
        if (!pad->gc && !pad->virt) continue;
        next[i].connected = 1;
        next[i].buttons = pad->sa_script_buttons;
        if (pad->gc) {
            for (int button = SDL_CONTROLLER_BUTTON_A; button < SDL_CONTROLLER_BUTTON_MAX; ++button) {
                if (button == SDL_CONTROLLER_BUTTON_RIGHTSTICK) continue; /* Reserved for FPS overlay. */
                if (SDL_GameControllerGetButton(pad->gc, button))
                    next[i].buttons |= sa_button(keycode(button));
            }
        }
        memcpy(next[i].axes, pad->axes, sizeof(next[i].axes));
    }
    pthread_mutex_lock(&mc_pad_lock);
    memcpy(mc_published, next, sizeof(next));
    pthread_mutex_unlock(&mc_pad_lock);
}

void superalloy_input_snapshot(MaidenCopsPad snapshot[SUPERALLOY_PADS])
{
    pthread_mutex_lock(&mc_pad_lock);
    memcpy(snapshot, mc_published, sizeof(mc_published));
    pthread_mutex_unlock(&mc_pad_lock);
}
