#define _DEFAULT_SOURCE
#include <SDL.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __linux__
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

#ifndef GPIOHANDLE_REQUEST_BIAS_PULL_UP
#define GPIOHANDLE_REQUEST_BIAS_PULL_UP (1UL << 5)
#endif

#define WIDTH 64
#define HEIGHT 128
#define OLED_WIDTH 128
#define OLED_HEIGHT 64
#define FPS 120
#define MAX_CATCHUP_MS 100
#define RESTART_RELEASE_MS 150
#define ACTION_DURATION_FRAMES (700 * FPS / 1000)
#define MAX_GAME_SPEED 1.8
#define SPEED_RAMP_SECONDS 180.0
#define PLAYER_Y 112
#define SCROLL_SPEED 60.0
#define MAX_STAGGER 8
#define MAX_WAGONS 5
#define MAX_OBSTACLES 96
#define MAX_ITEMS 128
#define TIME_SCORE_FILE "score.txt"
#define COIN_SCORE_FILE "coin_score.txt"
#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))

typedef struct {
    int width, height;
    const char *const *rows;
} Sprite;

static const char *const start_train_rows[] = {
    "11111111111100000000000","11111111111100000000000","11111111111100000000000",
    "11111111111100000000000","11111111111100000000000","11111111111100000000000",
    "11111111111100000000000","11111111111100000000000","11111111111100000000000",
    "11111111111100000000000","11111111111100000000000","11111111111100000000000",
    "11111111111100000000000","11111111111100000000000","11111111111100000000000",
    "11111111111100000000000","11111111111100000000000","11111111111100000000000",
    "11111111111100000000000","11111111111100000000000","11111111111100000000000",
    "11111111111100000000000","00111111110000000000000","00111111110000000000000",
    "00111111110000000000000","11111111111100000000000","11111111111100000000000",
    "11111111111100000000000","11111111111100000000000","11111111111100000000000",
    "11111111111100000000000","11111111111100000000000","11111111111100111000000",
    "11111111111100111000000","11111111111101111100000","11111111111100111000000",
    "11111111111100111000000","11111111111100101000000","11111111111100000000000",
    "11111111111100000000000","11111111111100000000000","11111111111100000000000",
    "11111111111100000000000","11111111111100010000000","11111111111101110000000",
    "11111111111111111000000","11111111111101110000001","11111111111111111011111",
    "11111111111111011010001","00111111110000000000000"
};
static const char *const train_rows[] = {
    "111111111111","111111111111","111111111111","111111111111","111111111111",
    "111111111111","111111111111","111111111111","111111111111","111111111111",
    "111111111111","111111111111","111111111111","111111111111","111111111111",
    "111111111111","111111111111","111111111111","111111111111","111111111111",
    "111111111111","111111111111","111111111111","111111111111","111111111111"
};
static const char *const coin_rows[] = {
    "001100","001100","110011","110011","001100","001100"
};
static const char *const up_rows[] = {
    "111111111","111111111","111111111","111111111","111111111",
    "111111111","100000001","100000001","100000001","100000001"
};
static const char *const down_rows[] = {
    "100000001","100000001","100000001","100000001","100000001",
    "111111111","111111111","111111111","111111111"
};
static const char *const normal_rows[] = {
    "01110","01110","11111","01110","01110","01010"
};
static const char *const short_character_rows[] = {
    "01110","11111","11111","01010"
};
static const char *const ramp_rows[] = {
    "111111111111","111111111111","111111111111","111111111111",
    "111111111111","111111111111","111111111111","111111111111",
    "111111111111","111111111111","111111111111","111111111111",
    "111111111111","001111111100","000100001000","000111111000",
    "000100001000","000111111000"
};
static const char *const shoe_rows[] = {"0110110","0110110","1110111"};
static const char *const ghost_rows[] = {
    "101010","010101","101010","010101","101010","010101"
};

static const Sprite SPR_START_TRAIN = {23, 50, start_train_rows};
static const Sprite SPR_TRAIN = {12, 25, train_rows};
static const Sprite SPR_COIN = {6, 6, coin_rows};
static const Sprite SPR_UP = {9, 10, up_rows};
static const Sprite SPR_DOWN = {9, 9, down_rows};
static const Sprite SPR_NORMAL = {5, 6, normal_rows};
static const Sprite SPR_JUMP = {5, 4, short_character_rows};
static const Sprite SPR_DODGE = {5, 4, short_character_rows};
static const Sprite SPR_RAMP = {12, 18, ramp_rows};
static const Sprite SPR_SHOE = {7, 3, shoe_rows};
static const Sprite SPR_GHOST = {6, 6, ghost_rows};

typedef enum { OBS_UP, OBS_DOWN, OBS_TRAIN } ObstacleKind;
typedef enum { ITEM_COIN, ITEM_SHOE, ITEM_GHOST } ItemKind;
typedef enum { PLAYER_NORMAL, PLAYER_JUMPING, PLAYER_DODGING } PlayerState;

typedef struct {
    int kind, lane, length, ramp;
    int id;
    double y;
} Obstacle;

typedef struct {
    ItemKind kind;
    int lane;
    double y;
} Item;

typedef struct {
    int lane, riding_id;
    PlayerState state;
    const Sprite *sprite;
    bool on_train, jump_started_on_train;
    int ghost_frames, shoe_frames, action_frames;
    int x;
} Player;

typedef struct { int x, y, w, h; } Rect;

typedef struct {
    uint64_t last, frequency, phase;
} GameClock;

typedef enum { BUTTON_RELEASED, BUTTON_HELD, BUTTON_MENU_HELD } ButtonState;
typedef struct {
    SDL_Keycode key;
    bool pressed, is_new;
} ButtonEvent;

static GameClock game_clock;
static uint8_t pixels[WIDTH * HEIGHT];
static Obstacle obstacles[MAX_OBSTACLES];
static Item coins[MAX_ITEMS], addons[MAX_ITEMS];
static int obstacle_count, coin_count, addon_count, next_obstacle_id = 1;
static int coin_score, score_high, coin_high;
static ButtonState buttons[2][SDL_NUM_SCANCODES];  // Keyboard and HAT
static double speed = 1.0, runtime_seconds;
static Player player;
static bool running = true;
static SDL_Window *window;
static SDL_Renderer *renderer;
static bool renderer_vsync;
static SDL_Texture *texture;
static uint32_t display_pixels[WIDTH * HEIGHT];
static Uint32 hat_event_type = (Uint32)-1;

#ifdef __linux__
typedef struct {
    int spi_fd, dc_fd, reset_fd;
    int input_fd;
    bool ready, frame_valid;
    uint8_t last_frame[OLED_WIDTH * OLED_HEIGHT / 8];
} Hardware;
static Hardware hw = {.spi_fd = -1, .dc_fd = -1, .reset_fd = -1, .input_fd = -1};
static SDL_Thread *hat_thread;
static SDL_atomic_t stop_hat_poll;
static const int hat_gpio[] = {6, 19, 5, 26, 13, 21, 20, 16};
static const SDL_Keycode hat_keys[] = {
    SDLK_LEFT, SDLK_RIGHT, SDLK_DOWN, SDLK_UP,
    SDLK_RETURN, SDLK_w, SDLK_s, SDLK_r
};

static int gpio_output(int pin, int initial, const char *label) {
    int chip = open("/dev/gpiochip0", O_RDONLY);
    if (chip < 0) return -1;
    struct gpiohandle_request req = {0};
    req.lineoffsets[0] = (uint32_t)pin;
    req.lines = 1;
    req.flags = GPIOHANDLE_REQUEST_OUTPUT;
    req.default_values[0] = (uint8_t)initial;
    snprintf(req.consumer_label, sizeof(req.consumer_label), "%s", label);
    int result = ioctl(chip, GPIO_GET_LINEHANDLE_IOCTL, &req);
    close(chip);
    return result < 0 ? -1 : req.fd;
}

static int gpio_inputs(void) {
    int chip = open("/dev/gpiochip0", O_RDONLY);
    if (chip < 0) return -1;
    struct gpiohandle_request req = {0};
    req.lines = (uint32_t)ARRAY_COUNT(hat_gpio);
    req.flags = GPIOHANDLE_REQUEST_INPUT | GPIOHANDLE_REQUEST_BIAS_PULL_UP;
    for (size_t i = 0; i < ARRAY_COUNT(hat_gpio); ++i)
        req.lineoffsets[i] = (uint32_t)hat_gpio[i];
    snprintf(req.consumer_label, sizeof(req.consumer_label), "subway-hat-buttons");
    int result = ioctl(chip, GPIO_GET_LINEHANDLE_IOCTL, &req);
    if (result < 0 && errno == EINVAL) {
        req.flags = GPIOHANDLE_REQUEST_INPUT;
        result = ioctl(chip, GPIO_GET_LINEHANDLE_IOCTL, &req);
    }
    close(chip);
    return result < 0 ? -1 : req.fd;
}

static bool gpio_set(int fd, int value) {
    struct gpiohandle_data data = {0};
    data.values[0] = (uint8_t)value;
    return ioctl(fd, GPIOHANDLE_SET_LINE_VALUES_IOCTL, &data) == 0;
}

static bool spi_send(const uint8_t *data, size_t length, bool is_data) {
    if (hw.spi_fd < 0 || !gpio_set(hw.dc_fd, is_data)) return false;
    size_t sent = 0;
    while (sent < length) {
        ssize_t n = write(hw.spi_fd, data + sent, length - sent);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        sent += (size_t)n;
    }
    return true;
}

static int SDLCALL poll_hat(void *unused) {
    (void)unused;
    struct gpiohandle_data data;
    bool raw[8] = {0}, stable[8] = {0};
    uint64_t changed[8] = {0};
    while (!SDL_AtomicGet(&stop_hat_poll)) {
        if (ioctl(hw.input_fd, GPIOHANDLE_GET_LINE_VALUES_IOCTL, &data) == 0) {
            uint64_t now = SDL_GetTicks();
            for (int i = 0; i < 8; ++i) {
                bool pressed = !data.values[i];
                if (pressed != raw[i]) {
                    raw[i] = pressed;
                    changed[i] = now;
                } else if (pressed != stable[i] && now - changed[i] >= 5) {
                    stable[i] = pressed;
                    SDL_Event event = {0};
                    event.type = (Uint32)hat_event_type;
                    event.user.code = (int)hat_keys[i];
                    event.user.data1 = (void *)(intptr_t)pressed;
                    SDL_PushEvent(&event);
                }
            }
        }
        SDL_Delay(5);
    }
    return 0;
}

static void oled_close(void) {
    if (hw.spi_fd >= 0) {
        const uint8_t off = 0xAE;
        spi_send(&off, 1, false);
        close(hw.spi_fd);
    }
    if (hw.dc_fd >= 0) close(hw.dc_fd);
    if (hw.reset_fd >= 0) close(hw.reset_fd);
    if (hw.input_fd >= 0) close(hw.input_fd);
    hw = (Hardware){.spi_fd = -1, .dc_fd = -1, .reset_fd = -1, .input_fd = -1};
}

static bool oled_init(void) {
    hw.spi_fd = open("/dev/spidev0.0", O_RDWR);
    if (hw.spi_fd < 0) return false;
    uint8_t mode = SPI_MODE_0, bits = 8;
    uint32_t hz = 8000000;
    if (ioctl(hw.spi_fd, SPI_IOC_WR_MODE, &mode) < 0 ||
        ioctl(hw.spi_fd, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0 ||
        ioctl(hw.spi_fd, SPI_IOC_WR_MAX_SPEED_HZ, &hz) < 0) {
        oled_close();
        return false;
    }
    hw.dc_fd = gpio_output(24, 0, "subway-oled-dc");
    hw.reset_fd = gpio_output(25, 1, "subway-oled-reset");
    if (hw.dc_fd < 0 || hw.reset_fd < 0) {
        oled_close();
        return false;
    }
    gpio_set(hw.reset_fd, 0);
    SDL_Delay(10);
    gpio_set(hw.reset_fd, 1);
    SDL_Delay(100);
    // Use the fastest panel scan (D5 F0) and stay dark until the first frame is loaded.
    const uint8_t init[] = {
        0xAE, 0xD5, 0xF0, 0xA8, 0x3F, 0xD3, 0x00, 0x40,
        0xA1, 0xC8, 0xDA, 0x12, 0x81, 0x80, 0xD9, 0x22,
        0xDB, 0x35, 0xAD, 0x8B, 0xA4, 0xA6
    };
    if (!spi_send(init, sizeof(init), false)) {
        oled_close();
        return false;
    }
    hw.ready = true;
    return true;
}

static bool hat_init(void) {
    hw.input_fd = gpio_inputs();
    if (hw.input_fd < 0) return false;
    hat_event_type = SDL_RegisterEvents(1);
    if (hat_event_type == (Uint32)-1) {
        close(hw.input_fd);
        hw.input_fd = -1;
        return false;
    }
    SDL_AtomicSet(&stop_hat_poll, 0);
    hat_thread = SDL_CreateThread(poll_hat, "hat-buttons", NULL);
    if (!hat_thread) {
        close(hw.input_fd);
        hw.input_fd = -1;
        return false;
    }
    return true;
}

static void oled_show(void) {
    if (!hw.ready) return;
    uint8_t frame[sizeof(hw.last_frame)] = {0};
    for (int y = 0; y < HEIGHT; ++y) {
        for (int x = 0; x < WIDTH; ++x) {
            int ox = y, oy = WIDTH - 1 - x;
            if (pixels[y * WIDTH + x])
                frame[(oy / 8) * OLED_WIDTH + ox] |= (uint8_t)(1U << (oy % 8));
        }
    }
    // SH1106 requires a separate address for each page. Trim unchanged columns.
    for (int page = 0; page < OLED_HEIGHT / 8; ++page) {
        const uint8_t *data = frame + page * OLED_WIDTH;
        int first = 0, end = OLED_WIDTH;
        if (hw.frame_valid) {
            const uint8_t *old = hw.last_frame + page * OLED_WIDTH;
            while (first < end && data[first] == old[first]) ++first;
            if (first == end) continue;
            while (data[end - 1] == old[end - 1]) --end;
        }
        int column = first + 2;  // Visible columns start at RAM column 2.
        uint8_t command[] = {(uint8_t)(0xB0 | page), (uint8_t)(column & 0x0F),
                             (uint8_t)(0x10 | (column >> 4))};
        if (!spi_send(command, sizeof(command), false) ||
            !spi_send(data + first, end - first, true)) {
            hw.frame_valid = false;  // Retry a full frame after a partial write.
            return;
        }
    }
    if (!hw.frame_valid) {
        const uint8_t on = 0xAF;
        if (!spi_send(&on, 1, false)) return;
    }
    memcpy(hw.last_frame, frame, sizeof(frame));
    hw.frame_valid = true;
}
#else
static bool oled_init(void) { return false; }
static bool hat_init(void) { return false; }
static void oled_show(void) {}
static void oled_close(void) {}
#endif

static const Sprite *item_sprite(ItemKind kind) {
    switch (kind) {
        case ITEM_COIN: return &SPR_COIN;
        case ITEM_SHOE: return &SPR_SHOE;
        case ITEM_GHOST: return &SPR_GHOST;
    }
    return NULL;
}

static void clear_pixels(uint8_t color) {
    memset(pixels, color, sizeof(pixels));
}

static void put_pixel(int x, int y, uint8_t color) {
    if (x >= 0 && x < WIDTH && y >= 0 && y < HEIGHT)
        pixels[y * WIDTH + x] = color;
}

static void draw_sprite(int x, int y, const Sprite *sprite, bool invert) {
    uint8_t color = invert ? 1 : 0;
    for (int sy = 0; sy < sprite->height; ++sy)
        for (int sx = 0; sx < sprite->width; ++sx)
            if (sprite->rows[sy][sx] == '1')
                put_pixel(x + sx, y + sy, color);
}

static bool rect_overlap(Rect a, Rect b) {
    return a.x < b.x + b.w && b.x < a.x + a.w &&
           a.y < b.y + b.h && b.y < a.y + a.h;
}

static bool sprite_overlap_region(const Sprite *a, int ax, int ay, int a_off_x,
                                  int a_off_y, int a_width, int a_height,
                                  const Sprite *b, int bx, int by) {
    Rect ra = {ax + a_off_x, ay + a_off_y, a_width, a_height};
    Rect rb = {bx, by, b->width, b->height};
    if (!rect_overlap(ra, rb)) return false;
    int left = ra.x > rb.x ? ra.x : rb.x;
    int top = ra.y > rb.y ? ra.y : rb.y;
    int right = ra.x + ra.w < rb.x + rb.w ? ra.x + ra.w : rb.x + rb.w;
    int bottom = ra.y + ra.h < rb.y + rb.h ? ra.y + ra.h : rb.y + rb.h;
    for (int y = top; y < bottom; ++y)
        for (int x = left; x < right; ++x)
            if (a->rows[y - ay - a_off_y][x - ax - a_off_x] == '1' &&
                b->rows[y - by][x - bx] == '1')
                return true;
    return false;
}

static bool sprite_overlap(const Sprite *a, int ax, int ay,
                           const Sprite *b, int bx, int by) {
    return sprite_overlap_region(a, ax, ay, 0, 0, a->width, a->height,
                                 b, bx, by);
}

static bool player_overlap(const Sprite *other, int ox, int oy) {
    const Sprite *p = player.sprite;
    if (p->width <= 2 || p->height <= 2)
        return sprite_overlap(p, player.x, PLAYER_Y, other, ox, oy);
    return sprite_overlap_region(p, player.x, PLAYER_Y, 1, 1,
                                 p->width - 2, p->height - 2, other, ox, oy);
}

static uint32_t random_int(uint32_t max) {
    return max ? (uint32_t)rand() % max : 0;
}

static int lane_x(int lane, int width) {
    int left = lane == 0 ? 0 : (lane == 1 ? 22 : 43);
    int right = lane == 0 ? 21 : (lane == 1 ? 42 : WIDTH);
    return (left + right) / 2 - width / 2;
}

static int item_x(int lane, const Sprite *sprite, bool powerup) {
    static const int regular_offset[] = {0, 2, 3};
    static const int power_offset[] = {0, 1, 3};
    return (lane == 0 ? 10 : lane == 1 ? 30 : 50) - sprite->width / 2 +
           (powerup ? power_offset[lane] : regular_offset[lane]);
}

static int obstacle_x(int lane, const Sprite *sprite) {
    return lane_x(lane, sprite->width);
}

static void draw_text(int x, int y, const char *text, uint8_t color);
static int glyph_row(char c, int row);

static void draw_text(int x, int y, const char *text, uint8_t color) {
    int width = (int)strlen(text) * 4 - 1;
    if (width < 0) return;
    if (x == -1) x = (WIDTH - width) / 2;
    for (size_t i = 0; text[i]; ++i) {
        for (int gy = 0; gy < 5; ++gy) {
            int bits = glyph_row(text[i], gy);
            for (int gx = 0; gx < 3; ++gx)
                if (bits & (1 << (2 - gx)))
                    put_pixel(x + (int)i * 4 + gx, y + gy, color);
        }
    }
}

static int glyph_row(char c, int row) {
    static const uint8_t letters[26][5] = {
        {2,5,7,5,5},{6,5,6,5,6},{3,4,4,4,3},{6,5,5,5,6},{7,4,6,4,7},
        {7,4,6,4,4},{3,4,5,5,3},{5,5,7,5,5},{7,2,2,2,7},{1,1,1,5,2},
        {5,5,6,5,5},{4,4,4,4,7},{5,7,7,5,5},{5,7,7,7,5},{2,5,5,5,2},
        {6,5,6,4,4},{2,5,5,7,3},{6,5,6,5,5},{3,4,2,1,6},{7,2,2,2,2},
        {5,5,5,5,7},{5,5,5,5,2},{5,5,7,7,5},{5,5,2,5,5},{5,5,2,2,2},
        {7,1,2,4,7}
    };
    static const uint8_t digits[10][5] = {
        {7,5,5,5,7},{2,6,2,2,7},{6,1,2,4,7},{6,1,2,1,6},
        {5,5,7,1,1},{7,4,6,1,6},{3,4,6,5,2},{7,1,2,2,2},
        {2,5,2,5,2},{2,5,3,1,6}
    };
    if (row < 0 || row >= 5) return 0;
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (c >= 'A' && c <= 'Z') return letters[c - 'A'][row];
    if (c >= '0' && c <= '9') return digits[c - '0'][row];
    if (c == ':') return row == 1 || row == 3 ? 2 : 0;
    return 0;
}

static void draw_menu(const char **lines, int count, const char *coin_text) {
    int line_gap = 4;
    int total = count * (5 + line_gap) + SPR_COIN.height;
    int y = (HEIGHT - total) / 2 - 16;
    clear_pixels(0);
    for (int i = 0; i < count; ++i) {
        draw_text(-1, y, lines[i], 1);
        y += 5 + line_gap;
    }
    // Center the coin and its label as one row, with a one-pixel gap.
    int text_width = (int)strlen(coin_text) * 4 - 1;
    int x = (WIDTH - SPR_COIN.width - 1 - text_width) / 2;
    draw_sprite(x, y, &SPR_COIN, true);
    draw_text(x + SPR_COIN.width + 1, y, coin_text, 1);
    draw_sprite(1, HEIGHT - SPR_START_TRAIN.height, &SPR_START_TRAIN, true);
}

static void present(void) {
    for (int i = 0; i < WIDTH * HEIGHT; ++i)
        display_pixels[i] = pixels[i] ? 0xFFFFFFFFU : 0xFF000000U;
    SDL_UpdateTexture(texture, NULL, display_pixels, WIDTH * (int)sizeof(uint32_t));
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
    oled_show();
}

static void wait_menu_frame(uint64_t start) {
    if (renderer_vsync) return;
    uint64_t elapsed = SDL_GetTicks() - start;
    if (elapsed < 1000 / FPS) SDL_Delay((Uint32)(1000 / FPS - elapsed));
}

static int steps_due(GameClock *clock, uint64_t now) {
    uint64_t elapsed = now - clock->last;
    clock->last = now;
    // Drop excess time after a long stall so the player can still react.
    uint64_t limit = clock->frequency * MAX_CATCHUP_MS / 1000;
    if (elapsed > limit) elapsed = limit;

    // Scale before dividing so fractional steps survive across frames.
    clock->phase += elapsed * FPS;
    int steps = (int)(clock->phase / clock->frequency);
    clock->phase %= clock->frequency;
    return steps;
}

static Uint32 ms_until_step(const GameClock *clock) {
    uint64_t remaining = clock->frequency - clock->phase;
    uint64_t rate = clock->frequency * FPS;
    return (Uint32)((remaining * 1000 + rate - 1) / rate);
}

static void save_highscore(const char *path, int value) {
    FILE *file = fopen(path, "w");
    if (!file) {
        perror(path);
        return;
    }
    int written = fprintf(file, "%d", value);
    if (fclose(file) != 0 || written < 0) perror(path);
}

static int load_highscore(const char *path) {
    FILE *file = fopen(path, "r");
    if (!file) {
        if (errno == ENOENT) save_highscore(path, 0);
        else perror(path);
        return 0;
    }
    int value;
    if (fscanf(file, "%d", &value) != 1 || value < 0) value = 0;
    fclose(file);
    return value;
}

// Keep physical button state across menus and runs. A press used in a menu
// stays consumed until release, even if the keyboard sends auto-repeat events.
static bool read_button(const SDL_Event *event, bool in_menu, ButtonEvent *button) {
    bool hat = event->type == hat_event_type;
    if (!hat && event->type != SDL_KEYDOWN && event->type != SDL_KEYUP) return false;
    button->key = hat ? (SDL_Keycode)event->user.code : event->key.keysym.sym;
    button->pressed = hat ? (intptr_t)event->user.data1 != 0 : event->type == SDL_KEYDOWN;
    SDL_Scancode sc = hat ? SDL_GetScancodeFromKey(button->key) : event->key.keysym.scancode;
    if (sc <= SDL_SCANCODE_UNKNOWN || sc >= SDL_NUM_SCANCODES) return false;

    ButtonState *state = &buttons[hat][sc];
    button->is_new = button->pressed && *state == BUTTON_RELEASED && (hat || !event->key.repeat);
    if (!button->pressed) *state = BUTTON_RELEASED;
    else if (*state == BUTTON_MENU_HELD) return false;
    else *state = in_menu ? BUTTON_MENU_HELD : BUTTON_HELD;
    return true;
}

static bool restart_held(void) {
    for (size_t i = 0; i < ARRAY_COUNT(buttons); ++i)
        if (buttons[i][SDL_SCANCODE_UP] || buttons[i][SDL_SCANCODE_RETURN]) return true;
    return false;
}

static bool menu_wait(bool is_start, int runtime, int collected) {
    char time_text[24], coin_text[16];
    snprintf(time_text, sizeof(time_text), "TIME: %d", runtime);
    snprintf(coin_text, sizeof(coin_text), ": %d", collected);
    const char *start_lines[] = {"PRESS UP", "TO START", "BEST SCORES", time_text};
    const char *release_lines[] = {"GAME OVER", "RELEASE", "BUTTONS", time_text};
    const char *end_lines[] = {"GAME OVER", "PRESS UP", "TO RESTART", time_text};
    if (is_start) draw_menu(start_lines, ARRAY_COUNT(start_lines), coin_text);
    else draw_menu(release_lines, ARRAY_COUNT(release_lines), coin_text);
    bool ready = is_start;
    Uint32 released_since = SDL_GetTicks();
    for (;;) {
        uint64_t frame_start = SDL_GetTicks();
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) {
                running = false;
                return false;
            }
            ButtonEvent button;
            if (!read_button(&event, true, &button)) continue;
            if (button.key == SDLK_UP || button.key == SDLK_RETURN ||
                (is_start && button.key == SDLK_w)) {
                if (ready && button.is_new) return true;
                released_since = SDL_GetTicks();
            }
        }
        // Drain queued presses first, then require a quiet release before rearming.
        if (!ready && !restart_held() && SDL_GetTicks() - released_since >= RESTART_RELEASE_MS) {
            ready = true;
            draw_menu(end_lines, ARRAY_COUNT(end_lines), coin_text);
        }
        present();
        wait_menu_frame(frame_start);
    }
}

static void reset_game(void);

static bool start_menu(void) {
    return menu_wait(true, score_high, coin_high);
}

static void end_menu(void) {
    int runtime = (int)runtime_seconds;
    if (runtime > score_high) {
        score_high = runtime;
        save_highscore(TIME_SCORE_FILE, score_high);
    }
    if (coin_score > coin_high) {
        coin_high = coin_score;
        save_highscore(COIN_SCORE_FILE, coin_high);
    }
    menu_wait(false, runtime, coin_score);
}

static void reset_player(void) {
    player = (Player){0};
    player.lane = 1;
    player.riding_id = -1;
    player.sprite = &SPR_NORMAL;
    player.state = PLAYER_NORMAL;
    player.x = lane_x(player.lane, player.sprite->width);
}

static int train_wagon_y(const Obstacle *obstacle, int wagon) {
    // Truncation maps both -0.5 and +0.5 to zero, pausing the train on entry.
    return (int)SDL_floor(obstacle->y) - wagon * SPR_TRAIN.height;
}

static double obstacle_tail(const Obstacle *o) {
    return o->y - (o->length - 1) * SPR_TRAIN.height;
}

static int train_wagon_x(const Obstacle *obstacle, int wagon) {
    return obstacle_x(obstacle->lane, wagon == 0 && obstacle->ramp ? &SPR_RAMP : &SPR_TRAIN);
}

static const Sprite *obstacle_sprite(const Obstacle *o) {
    return o->kind == OBS_UP ? &SPR_UP :
           o->kind == OBS_DOWN ? &SPR_DOWN :
           (o->ramp ? &SPR_RAMP : &SPR_TRAIN);
}

static const char *const patterns[] = {
#include "patterns.inc"
};

typedef struct {
    int bag[ARRAY_COUNT(patterns)], remaining, level;
    int sections, spacing;
    const char *row;
    bool mirror, swap_actions;
    double until_row, powerup_after;
} Track;

static Track track;

// Draw without replacement. Keep the previous tier for occasional easier
// sections, and switch tiers only at a section boundary.
static void start_section(void) {
    int level = (runtime_seconds >= 12) + (runtime_seconds >= 30) + (runtime_seconds >= 55);
    if (!track.remaining || level != track.level) {
        track.level = level;
        track.remaining = 0;
        for (size_t i = 0; i < ARRAY_COUNT(patterns); ++i) {
            int tier = patterns[i][0] - '0';
            if (tier <= level && tier >= level - 1)
                track.bag[track.remaining++] = (int)i;
        }
    }
    int pick = (int)random_int(track.remaining);
    track.row = patterns[track.bag[pick]] + 2;
    track.bag[pick] = track.bag[--track.remaining];
    track.mirror = random_int(2);
    track.swap_actions = random_int(2);
    track.spacing = 46 - 2 * level + (int)random_int(3);
    track.sections++;
}

static void spawn_pickup(int lane, double front) {
    ItemKind kind = ITEM_COIN;
    if (runtime_seconds >= track.powerup_after && random_int(10) == 0) {
        kind = random_int(2) ? ITEM_GHOST : ITEM_SHOE;
        track.powerup_after = runtime_seconds + 8;
    }
    Item item = {kind, lane, front - item_sprite(kind)->height};
    if (kind == ITEM_COIN) {
        if (coin_count < MAX_ITEMS) coins[coin_count++] = item;
    } else if (addon_count < MAX_ITEMS) {
        addons[addon_count++] = item;
    }
}

static int train_length(char tile) {
    if (tile == 'R') return 4;
    return tile >= '3' && tile <= '0' + MAX_WAGONS ? tile - '0' : 0;
}

// Stagger the three lanes behind the spawn line. Move a whole train as
// one object so its wagons and collision bounds stay together.
static void spawn_row(void) {
    if (!track.row) start_section();
    int lead = (int)random_int(3);
    int middle = (lead + 1 + (int)random_int(2)) % 3;
    int stagger[3] = {0};
    stagger[middle] = 3 + (int)random_int(2);
    stagger[3 - lead - middle] = MAX_STAGGER - (int)random_int(3);
    for (int lane = 0; lane < 3; lane++) {
        char tile = track.row[track.mirror ? 2 - lane : lane];
        if (tile == '.') continue;
        double front = -track.until_row - stagger[lane];
        if (tile == 'o') {
            spawn_pickup(lane, front);
            continue;
        }
        int wagons = train_length(tile);
        bool jump = (tile == 'J') != track.swap_actions;
        ObstacleKind kind = wagons ? OBS_TRAIN : (jump ? OBS_DOWN : OBS_UP);
        if (obstacle_count >= MAX_OBSTACLES) continue;
        Obstacle *o = &obstacles[obstacle_count++];
        *o = (Obstacle){kind, lane, wagons ? wagons : 1, tile == 'R', next_obstacle_id++, 0};
        o->y = front - obstacle_sprite(o)->height;
    }

    if (track.row[3]) {
        track.row += 4;
        track.until_row += track.spacing;
        return;
    }
    track.row = NULL;
    // Measure the break from the last wagon so even an outer-lane exit
    // leaves time for two steps. Every fourth break is longer.
    double tail = 0;
    for (int i = 0; i < obstacle_count; ++i) {
        double top = obstacle_tail(&obstacles[i]);
        if (top < tail) tail = top;
    }
    track.until_row = -tail + 56 - 4 * track.level + (int)random_int(9);
    if (track.sections % 4 == 0) track.until_row += 30;
}

static void reset_game(void) {
    obstacle_count = coin_count = addon_count = 0;
    next_obstacle_id = 1;
    speed = 1.0;
    runtime_seconds = 0;
    track = (Track){.powerup_after = 8};
    spawn_row();
    reset_player();
    coin_score = 0;
    // Both collisions and leaving the track can open a blocking menu.
    game_clock = (GameClock){.last = SDL_GetPerformanceCounter(),
                             .frequency = SDL_GetPerformanceFrequency()};
}

static void draw_train_obstacle(const Obstacle *o, Rect *rects, int *rect_count) {
    for (int w = 0; w < o->length; ++w) {
        const Sprite *s = w == 0 && o->ramp ? &SPR_RAMP : &SPR_TRAIN;
        int x = train_wagon_x(o, w), y = train_wagon_y(o, w);
        draw_sprite(x, y, s, false);
        rects[(*rect_count)++] = (Rect){x, y, s->width, s->height};
    }
}

static bool overlaps_train_rect(const Sprite *s, int x, int y,
                                const Rect *rects, int count) {
    Rect r = {x, y, s->width, s->height};
    for (int i = 0; i < count; ++i)
        if (rect_overlap(r, rects[i])) return true;
    return false;
}

static void draw_hud(void) {
    for (int y = 0; y < 12; ++y)
        for (int x = 0; x < WIDTH; ++x) put_pixel(x, y, 1);
    for (int x = 0; x < WIDTH; ++x) put_pixel(x, 11, 0);
    draw_sprite(2, 3, &SPR_COIN, false);
    char score[16];
    snprintf(score, sizeof(score), "%d", coin_score);
    draw_text(10, 3, score, 0);
    char elapsed[16];
    snprintf(elapsed, sizeof(elapsed), "%d", (int)runtime_seconds);
    draw_text((WIDTH - ((int)strlen(elapsed) * 4 - 1)) / 2, 3, elapsed, 0);
    if (player.shoe_frames > 0) draw_sprite(47, 5, &SPR_SHOE, false);
    if (player.ghost_frames > 0) draw_sprite(57, 3, &SPR_GHOST, false);
}

static void draw_game(void) {
    clear_pixels(1);
    for (int y = 0; y < HEIGHT; ++y) {
        put_pixel(21, y, 0);
        put_pixel(42, y, 0);
    }
    Rect train_rects[MAX_OBSTACLES * MAX_WAGONS];
    int train_rect_count = 0;
    for (int i = 0; i < obstacle_count; ++i) {
        Obstacle *o = &obstacles[i];
        if (o->kind == OBS_TRAIN) {
            draw_train_obstacle(o, train_rects, &train_rect_count);
        } else {
            const Sprite *s = obstacle_sprite(o);
            draw_sprite(obstacle_x(o->lane, s), (int)o->y, s, false);
        }
    }
    draw_sprite(player.x, PLAYER_Y, player.sprite,
                overlaps_train_rect(player.sprite, player.x, PLAYER_Y,
                                    train_rects, train_rect_count));
    for (int i = 0; i < addon_count; ++i) {
        const Sprite *s = item_sprite(addons[i].kind);
        int x = item_x(addons[i].lane, s, true);
        draw_sprite(x, (int)addons[i].y, s,
                    overlaps_train_rect(s, x, (int)addons[i].y, train_rects, train_rect_count));
    }
    for (int i = 0; i < coin_count; ++i) {
        int x = item_x(coins[i].lane, &SPR_COIN, false);
        draw_sprite(x, (int)coins[i].y, &SPR_COIN,
                    overlaps_train_rect(&SPR_COIN, x, (int)coins[i].y,
                                        train_rects, train_rect_count));
    }
    draw_hud();
}

static void add_scroll_items(double delta) {
    double distance = SCROLL_SPEED * speed * delta;
    for (int i = 0; i < coin_count; ++i) coins[i].y += distance;
    for (int i = 0; i < addon_count; ++i) addons[i].y += distance;
    for (int i = 0; i < obstacle_count; ++i) obstacles[i].y += distance;
    track.until_row -= distance;
    if (track.until_row <= 0) spawn_row();
}

static void remove_offscreen(void) {
    for (int i = obstacle_count - 1; i >= 0; --i) {
        if (obstacle_tail(&obstacles[i]) >= HEIGHT)
            obstacles[i] = obstacles[--obstacle_count];
    }
    for (int i = coin_count - 1; i >= 0; --i)
        if (coins[i].y >= HEIGHT) coins[i] = coins[--coin_count];
    for (int i = addon_count - 1; i >= 0; --i)
        if (addons[i].y >= HEIGHT) addons[i] = addons[--addon_count];
}

static void collect_items(void) {
    for (int i = coin_count - 1; i >= 0; --i) {
        if (coins[i].lane != player.lane) continue;
        int x = item_x(coins[i].lane, &SPR_COIN, false);
        if (sprite_overlap(player.sprite, player.x, PLAYER_Y,
                           &SPR_COIN, x, (int)coins[i].y)) {
            coin_score++;
            coins[i] = coins[--coin_count];
        }
    }
    for (int i = addon_count - 1; i >= 0; --i) {
        if (addons[i].lane != player.lane) continue;
        const Sprite *s = item_sprite(addons[i].kind);
        if (!sprite_overlap(player.sprite, player.x, PLAYER_Y,
                            s, item_x(addons[i].lane, s, true), (int)addons[i].y))
            continue;
        if (addons[i].kind == ITEM_GHOST && player.ghost_frames == 0)
            player.ghost_frames = FPS * 250 / 60;
        if (addons[i].kind == ITEM_SHOE && player.shoe_frames == 0)
            player.shoe_frames = FPS * 250 / 60;
        addons[i] = addons[--addon_count];
    }
}

static bool player_on_train(void) {
    for (int i = 0; i < obstacle_count; ++i) {
        Obstacle *o = &obstacles[i];
        if (o->kind != OBS_TRAIN || o->lane != player.lane) continue;
        bool roof_jump = player.state == PLAYER_JUMPING &&
                         (player.jump_started_on_train || player.shoe_frames > 0);
        for (int w = 0; w < o->length; ++w) {
            bool ramp = w == 0 && o->ramp;
            if (!ramp && !roof_jump && player.riding_id != o->id) continue;
            const Sprite *s = ramp ? &SPR_RAMP : &SPR_TRAIN;
            if (sprite_overlap(player.sprite, player.x, PLAYER_Y,
                               s, train_wagon_x(o, w), train_wagon_y(o, w))) {
                player.riding_id = o->id;
                return true;
            }
        }
    }
    player.riding_id = -1;
    return false;
}

static bool train_collision(const Obstacle *o) {
    if (player.on_train) return false;
    for (int w = 0; w < o->length; ++w) {
        if (w == 0 && o->ramp) continue;
        if (player_overlap(&SPR_TRAIN, train_wagon_x(o,w), train_wagon_y(o,w)))
            return true;
    }
    return false;
}

static bool collision_for(const Obstacle *o) {
    if (o->lane != player.lane) return false;
    if (o->kind == OBS_TRAIN)
        return train_collision(o);
    const Sprite *s = obstacle_sprite(o);
    int x = obstacle_x(o->lane, s);
    if (!player_overlap(s, x, (int)o->y)) return false;
    if (o->kind == OBS_DOWN && player.state == PLAYER_JUMPING) return false;
    if (o->kind == OBS_UP &&
        (player.state == PLAYER_DODGING ||
         (player.state == PLAYER_JUMPING && player.shoe_frames > 0)))
        return false;
    return true;
}

static bool game_over_menu(void) {
    end_menu();
    if (!running) return false;
    reset_game();
    return true;
}

static void on_key(SDL_Keycode key, bool pressed, bool is_new) {
    if (!pressed) return;
    if (key == SDLK_UP || key == SDLK_w) {
        if (is_new || player.state != PLAYER_JUMPING) {
            player.jump_started_on_train = player.on_train;
            player.state = PLAYER_JUMPING;
            player.sprite = &SPR_JUMP;
            player.action_frames = ACTION_DURATION_FRAMES;
        }
    } else if (key == SDLK_DOWN || key == SDLK_s || key == SDLK_RETURN) {
        if (is_new || player.state != PLAYER_DODGING) {
            player.state = PLAYER_DODGING;
            player.sprite = &SPR_DODGE;
            player.action_frames = ACTION_DURATION_FRAMES;
        }
    } else if (!is_new) {
        return;
    } else if (key == SDLK_LEFT || key == SDLK_a) {
        if (player.lane == 0) {
            game_over_menu();
            return;
        }
        player.lane--;
        player.x = lane_x(player.lane, player.sprite->width);
    } else if (key == SDLK_RIGHT || key == SDLK_d) {
        if (player.lane == 2) {
            game_over_menu();
            return;
        }
        player.lane++;
        player.x = lane_x(player.lane, player.sprite->width);
    }
}

static bool update_game(double dt) {
    runtime_seconds += dt;
    speed += (MAX_GAME_SPEED - 1.0) * dt / SPEED_RAMP_SECONDS;
    if (speed > MAX_GAME_SPEED) speed = MAX_GAME_SPEED;
    if (player.action_frames == 0) {
        player.state = PLAYER_NORMAL;
        player.sprite = &SPR_NORMAL;
        player.x = lane_x(player.lane, player.sprite->width);
    }
    add_scroll_items(dt);
    remove_offscreen();
    collect_items();
    player.on_train = player_on_train();

    for (int i = 0; i < obstacle_count; ++i) {
        if (!collision_for(&obstacles[i])) continue;
        if (player.ghost_frames > 0) {
            player.ghost_frames = 0;
            obstacles[i] = obstacles[--obstacle_count];
            break;
        }
        return false;
    }
    if (player.action_frames > 0) player.action_frames--;
    if (player.ghost_frames > 0) player.ghost_frames--;
    if (player.shoe_frames > 0) player.shoe_frames--;
    return true;
}

static bool advance_game(int steps) {
    // Check collisions and expire actions on every tick, even on a slow display.
    for (int i = 0; i < steps; ++i)
        if (!update_game(1.0 / FPS)) return false;
    return true;
}

static void handle_events(bool *quit) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_QUIT) {
            *quit = true;
            running = false;
            return;
        }
        ButtonEvent button;
        if (read_button(&event, false, &button))
            on_key(button.key, button.pressed, button.is_new);
    }
}

int main(void) {
    srand((unsigned int)time(NULL));
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_EVENTS) < 0) {
        fprintf(stderr, "SDL initialization failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    window = SDL_CreateWindow("Subway", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                              WIDTH * 4, HEIGHT * 4, SDL_WINDOW_RESIZABLE);
    if (!window) {
        fprintf(stderr, "SDL window creation failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    renderer = SDL_CreateRenderer(window, -1,
                                  SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer)
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
    if (!renderer)
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    if (!renderer) {
        fprintf(stderr, "SDL renderer creation failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    SDL_RendererInfo renderer_info;
    if (SDL_GetRendererInfo(renderer, &renderer_info) == 0) {
        renderer_vsync = (renderer_info.flags & SDL_RENDERER_PRESENTVSYNC) != 0;
        fprintf(stderr, "SDL renderer: %s%s\n", renderer_info.name,
                renderer_vsync ? " (vsync)" : "");
    }
    SDL_RenderSetLogicalSize(renderer, WIDTH, HEIGHT);
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                SDL_TEXTUREACCESS_STREAMING, WIDTH, HEIGHT);
    if (!texture) {
        fprintf(stderr, "SDL texture creation failed: %s\n", SDL_GetError());
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    if (oled_init()) fprintf(stderr, "SH1106 OLED enabled\n");
    else fprintf(stderr, "SH1106 OLED unavailable; using SDL display only\n");
    if (hat_init()) fprintf(stderr, "Waveshare HAT controls enabled\n");
    else fprintf(stderr, "Waveshare HAT controls unavailable; using keyboard\n");
    score_high = load_highscore(TIME_SCORE_FILE);
    coin_high = load_highscore(COIN_SCORE_FILE);
    reset_player();
    if (!start_menu() || !running) goto cleanup;
    reset_game();

    while (running) {
        bool quit = false;
        handle_events(&quit);
        if (quit || !running) break;
        int steps = steps_due(&game_clock, SDL_GetPerformanceCounter());
        if (!steps) {
            SDL_Delay(ms_until_step(&game_clock));
            continue;
        }
        if (!advance_game(steps) && !game_over_menu()) break;
        draw_game();
        present();
    }

cleanup:
#ifdef __linux__
    SDL_AtomicSet(&stop_hat_poll, 1);
    if (hat_thread) SDL_WaitThread(hat_thread, NULL);
#endif
    oled_close();
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
