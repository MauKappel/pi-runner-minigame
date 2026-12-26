import errno
import math
import random
import threading
import time
from pathlib import Path

import pygame
import assets

try:
    import numpy as np
    import pygame.surfarray
except ImportError:
    np = None

# pygame setup
pygame.init()
screen = pygame.display.set_mode((64 * 4, 128 * 4), pygame.RESIZABLE)
pygame.display.set_caption("Subway")
canvas = pygame.Surface((64, 128))
clock = pygame.time.Clock()
running = True
assets = assets.SPRITES
LANE_X = (10, 30, 50)
LANE_DIVIDERS = (21, 42)
PLAYER_Y = 112
PLAYER_OBSTACLE_HITBOX_INSET = 1
_INVERTED_SPRITES = {}
_SPRITE_MASKS = {}
_PLAYER_HITBOX_IMAGES = {}
OLED_WIDTH, OLED_HEIGHT = 128, 64
TARGET_FPS = 120
MAX_CATCHUP_MS = 100
RESTART_RELEASE_MS = 150
BASE_SCROLL_SPEED = 60
MAX_GAME_SPEED = 1.8
SPEED_RAMP_SECONDS = 180.0
OLED_SPI_BAUDRATE = 8_000_000
HAT_DEBOUNCE_MS = 5
ACTION_DURATION_FRAMES = 700 * TARGET_FPS // 1000
POWERUP_DURATION_FRAMES = 250 * TARGET_FPS // 60


def pack_oled_frame(surface):
    frame = bytearray(OLED_WIDTH * OLED_HEIGHT // 8)
    if np is not None:
        pixels = pygame.surfarray.pixels2d(surface)
        weights = np.array((1, 2, 4, 8, 16, 32, 64, 128), dtype=np.uint8)
        for y in range(0, OLED_HEIGHT, 8):
            page = ((pixels[:, y:y + 8] != 0) * weights).sum(axis=1)
            frame[y // 8 * OLED_WIDTH:(y // 8 + 1) * OLED_WIDTH] = page.astype(np.uint8).tobytes()
        del pixels
        return frame

    pixels = pygame.image.tostring(surface, "P")
    for y in range(OLED_HEIGHT):
        page = (y // 8) * OLED_WIDTH
        mask = 1 << (y % 8)
        for x in range(OLED_WIDTH):
            if pixels[y * OLED_WIDTH + x] == 1:
                frame[page + x] |= mask
    return frame


class SH1106Display:
    def __init__(self, spi, dc, reset):
        self.spi, self.dc, self.reset = spi, dc, reset
        self.canvas = pygame.Surface((OLED_WIDTH, OLED_HEIGHT), depth=8)
        self.canvas.set_palette([(0, 0, 0), (255, 255, 255)])
        self.last_frame = None

    def send(self, command):
        self.write_batch(((False, command),))

    def write_batch(self, transfers):
        while not self.spi.try_lock():
            pass
        try:
            for is_data, data in transfers:
                self.dc.value = is_data
                self.spi.write(data)
        finally:
            self.spi.unlock()

    def show(self, surface):
        self.canvas.fill(0)
        self.canvas.blit(pygame.transform.rotate(surface, 90), (0, 0))
        frame = pack_oled_frame(self.canvas)
        if frame == self.last_frame:
            return

        # Prepare all changed spans before taking the SPI lock so pages go out back-to-back.
        transfers = []
        for page in range(OLED_HEIGHT // 8):
            offset = page * OLED_WIDTH
            data = frame[offset:offset + OLED_WIDTH]
            first, end = 0, OLED_WIDTH
            if self.last_frame is not None:
                old = self.last_frame[offset:offset + OLED_WIDTH]
                if data == old:
                    continue
                while data[first] == old[first]:
                    first += 1
                while data[end - 1] == old[end - 1]:
                    end -= 1
            column = first + 2  # Visible columns start at RAM column 2.
            command = bytes((0xB0 | page, column & 0x0F, 0x10 | (column >> 4)))
            transfers.append((False, command))
            transfers.append((True, data[first:end]))
        if self.last_frame is None:
            transfers.append((False, b"\xaf"))
        try:
            self.write_batch(transfers)
        except OSError:
            self.last_frame = None  # Retry the whole frame after a partial write.
            return
        self.last_frame = frame

    def close(self):
        self.send(b"\xae")
        for resource in (self.reset, self.dc, self.spi):
            resource.deinit()


def create_oled_display():
    resources = []
    stage = "loading Blinka drivers"
    try:
        import board
        import busio
        import digitalio

        stage = "opening the SPI bus"
        spi = busio.SPI(board.SCK, MOSI=board.MOSI)
        resources.append(spi)
        while not spi.try_lock():
            pass
        try:
            spi.configure(baudrate=OLED_SPI_BAUDRATE, polarity=0, phase=0)
        finally:
            spi.unlock()
        stage = "claiming GPIO24 for OLED data/command"
        dc = digitalio.DigitalInOut(board.D24)
        resources.append(dc)
        stage = "claiming GPIO25 for OLED reset"
        reset = digitalio.DigitalInOut(board.D25)
        resources.append(reset)
        stage = "configuring OLED control pins"
        dc.switch_to_output(value=False)
        reset.switch_to_output(value=True)

        display = SH1106Display(spi, dc, reset)
        stage = "resetting and initializing the SH1106"
        reset.value = False
        time.sleep(0.01)
        reset.value = True
        time.sleep(0.1)
        # Use the fastest panel scan (D5 F0) and stay dark until the first frame is loaded.
        display.send(bytes((
            0xAE, 0xD5, 0xF0, 0xA8, 0x3F, 0xD3, 0x00, 0x40,
            0xA1, 0xC8, 0xDA, 0x12, 0x81, 0x80, 0xD9, 0x22,
            0xDB, 0x35, 0xAD, 0x8B, 0xA4, 0xA6,
        )))
        return display
    except (ImportError, OSError, RuntimeError, ValueError, AttributeError, NotImplementedError) as error:
        for resource in reversed(resources):
            resource.deinit()
        if isinstance(error, OSError) and error.errno == errno.EBUSY:
            print(
                f"SH1106 OLED unavailable while {stage}; resource is busy. "
                "Check SPI/GPIO pin conflicts. "
                "Using Pygame display."
            )
            return None
        print(f"SH1106 OLED unavailable while {stage}; using Pygame display: {error}")
        return None


oled_display = create_oled_display()


def create_hat_inputs():
    pins = {
        pygame.K_LEFT: 6,
        pygame.K_RIGHT: 19,
        pygame.K_DOWN: 5,
        pygame.K_UP: 26,
        pygame.K_RETURN: 13,
        pygame.K_w: 21,
        pygame.K_s: 20,
        pygame.K_r: 16,
    }
    buttons = {}
    try:
        import board
        import digitalio

        for key, pin in pins.items():
            button = digitalio.DigitalInOut(getattr(board, f"D{pin}"))
            buttons[key] = button
            button.switch_to_input(pull=digitalio.Pull.UP)
    except (ImportError, OSError, RuntimeError, ValueError, AttributeError) as error:
        for button in buttons.values():
            button.deinit()
        print(f"HAT controls unavailable; using keyboard: {error}")
        return {}
    return buttons


hat_inputs = create_hat_inputs()
hat_poll_stop = threading.Event()


def poll_hat_buttons():
    states = {key: [False, False, time.monotonic()] for key in hat_inputs}
    while not hat_poll_stop.is_set():
        now = time.monotonic()
        for key, button in hat_inputs.items():
            pressed = not button.value
            state = states[key]
            if pressed != state[0]:
                state[0], state[2] = pressed, now
            elif pressed != state[1] and (now - state[2]) * 1000 >= HAT_DEBOUNCE_MS:
                state[1] = pressed
                event_type = pygame.KEYDOWN if pressed else pygame.KEYUP
                pygame.event.post(pygame.event.Event(event_type, key=key, hat=True))
        hat_poll_stop.wait(0.005)


hat_poll_thread = None
if hat_inputs:
    hat_poll_thread = threading.Thread(target=poll_hat_buttons, daemon=True)
    hat_poll_thread.start()


# A menu press stays consumed until that physical button is released.
held_keys = {}


def get_events(in_menu=False):
    global running
    while running:
        event = pygame.event.poll()
        if event.type == pygame.NOEVENT:
            return
        if event.type == pygame.QUIT:
            running = False
            return
        if event.type not in (pygame.KEYDOWN, pygame.KEYUP):
            continue
        button = (getattr(event, "hat", False), event.key)
        if event.type == pygame.KEYUP:
            held_keys.pop(button, None)
            if in_menu:
                yield event.key, False
        elif not held_keys.get(button):
            is_new = button not in held_keys and not getattr(event, "repeat", False)
            held_keys[button] = in_menu
            yield event.key, is_new


def lane_x(lane, image):
    lane_left = 0 if lane == 0 else LANE_DIVIDERS[lane - 1] + 1
    lane_right = (
        LANE_DIVIDERS[lane]
        if lane < len(LANE_DIVIDERS)
        else canvas.get_width()
    )
    return (lane_left + lane_right) // 2 - image.get_width() // 2


def save_highscore(path, value):
    try:
        path.write_text(str(value))
    except OSError as error:
        print(error)


def load_highscore(path):
    try:
        return max(0, int(path.read_text()))
    except FileNotFoundError:
        save_highscore(path, 0)
    except ValueError:
        pass
    except OSError as error:
        print(error)
    return 0


TIME_SCORE_FILE = Path("score.txt")
COIN_SCORE_FILE = Path("coin_score.txt")
time_highscore_save = load_highscore(TIME_SCORE_FILE)
coin_highscore_save = load_highscore(COIN_SCORE_FILE)


def invert_sprite(image):
    cache_key = id(image)
    if cache_key not in _INVERTED_SPRITES:
        inverted = pygame.Surface(image.get_size(), pygame.SRCALPHA)
        for y in range(image.get_height()):
            for x in range(image.get_width()):
                pixel = image.get_at((x, y))
                if pixel.a:
                    inverted.set_at(
                        (x, y),
                        (255 - pixel.r, 255 - pixel.g, 255 - pixel.b, pixel.a),
                    )
        _INVERTED_SPRITES[cache_key] = inverted
    return _INVERTED_SPRITES[cache_key]

def sprites_overlap(image_a, pos_a, image_b, pos_b):
    # Rect truncates fractional coordinates like C and blit(). get_rect rounds.
    rect_a = pygame.Rect(pos_a, image_a.get_size())
    rect_b = pygame.Rect(pos_b, image_b.get_size())
    if not rect_a.colliderect(rect_b):
        return False

    mask_a = _SPRITE_MASKS.get(id(image_a))
    if mask_a is None:
        mask_a = pygame.mask.from_surface(image_a)
        _SPRITE_MASKS[id(image_a)] = mask_a
    mask_b = _SPRITE_MASKS.get(id(image_b))
    if mask_b is None:
        mask_b = pygame.mask.from_surface(image_b)
        _SPRITE_MASKS[id(image_b)] = mask_b
    offset = (rect_b.left - rect_a.left, rect_b.top - rect_a.top)
    return mask_a.overlap(mask_b, offset) is not None

def player_obstacle_overlap(player, obstacle_image, obstacle_pos):
    inset = PLAYER_OBSTACLE_HITBOX_INSET
    image = player.image
    if image.get_width() <= inset * 2 or image.get_height() <= inset * 2:
        return sprites_overlap(image, player.pos, obstacle_image, obstacle_pos)

    hitbox_image = _PLAYER_HITBOX_IMAGES.get(id(image))
    if hitbox_image is None:
        # C offsets the hitbox on screen but samples from the sprite's origin.
        hitbox_image = image.subsurface(
            (0, 0, image.get_width() - inset * 2, image.get_height() - inset * 2)
        )
        _PLAYER_HITBOX_IMAGES[id(image)] = hitbox_image

    hitbox_pos = (player.pos.x + inset, player.pos.y + inset)
    return sprites_overlap(hitbox_image, hitbox_pos, obstacle_image, obstacle_pos)

def blit_sprite_on_train(sprite, train_rects):
    image = sprite.image
    sprite_rect = pygame.Rect(sprite.pos, image.get_size())
    if any(sprite_rect.colliderect(train_rect) for train_rect in train_rects):
        image = invert_sprite(image)
    canvas.blit(image, sprite.pos)

# Each row of the C bitmap font is three bits wide.
GLYPHS = dict(zip("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789:", (
    (2,5,7,5,5), (6,5,6,5,6), (3,4,4,4,3), (6,5,5,5,6), (7,4,6,4,7),
    (7,4,6,4,4), (3,4,5,5,3), (5,5,7,5,5), (7,2,2,2,7), (1,1,1,5,2),
    (5,5,6,5,5), (4,4,4,4,7), (5,7,7,5,5), (5,7,7,7,5), (2,5,5,5,2),
    (6,5,6,4,4), (2,5,5,7,3), (6,5,6,5,5), (3,4,2,1,6), (7,2,2,2,2),
    (5,5,5,5,7), (5,5,5,5,2), (5,5,7,7,5), (5,5,2,5,5), (5,5,2,2,2),
    (7,1,2,4,7),
    (7,5,5,5,7), (2,6,2,2,7), (6,1,2,4,7), (6,1,2,1,6), (5,5,7,1,1),
    (7,4,6,1,6), (3,4,6,5,2), (7,1,2,2,2), (2,5,2,5,2), (2,5,3,1,6),
    (0,2,0,2,0),
)))


def draw_text(x, y, text, color):
    if x == -1:
        x = (canvas.get_width() - (len(text) * 4 - 1)) // 2
    for char in text:
        for dy, bits in enumerate(GLYPHS.get(char, ())):
            for dx in range(3):
                if bits & (4 >> dx):
                    canvas.set_at((x + dx, y + dy), color)
        x += 4


def draw_hud(player):
    hud_height = 12
    pygame.draw.rect(canvas, "white", (0, 0, canvas.get_width(), hud_height))
    pygame.draw.line(canvas, "black", (0, hud_height - 1), (canvas.get_width(), hud_height - 1))

    canvas.blit(assets["coin"], (2, 3))
    draw_text(10, 3, str(coins_collected_game), "black")
    draw_text(-1, 3, str(int(runtime_seconds)), "black")

    if player.addon_shoe is not None:
        canvas.blit(assets["shoe"], (47, 5))
    if player.addon_ghost is not None:
        canvas.blit(assets["ghost"], (57, 3))

def present():
    target = canvas.get_rect().fit(screen.get_rect())
    screen.fill("black")
    screen.blit(pygame.transform.scale(canvas, target.size), target)
    pygame.display.flip()
    if oled_display is not None:
        oled_display.show(canvas)

class Player:
    def __init__(self, lane):
        self.lane = lane # Middle lane
        self.previous_lane = lane
        self.addon_ghost = None
        self.addon_shoe = None
        self.on_train = False
        self.riding_train = None
        self.jump_started_on_train = False
        self.state = "normal" # jumping, dodging
        self.image = assets["normal_character"]
        self.pos = pygame.Vector2(lane_x(lane, self.image), PLAYER_Y)
    def jump(self):
        self.jump_started_on_train = self.on_train
        self.state = "jumping"
        self.image = assets["jumping_character"]
    def dodge(self):
        self.state = "dodging"
        self.image = assets["dodging_character"]

class up_obstacle:
    def __init__(self, lane):
        self.lane = lane
        self.image = assets["up_obstacle"]
        self.pos = pygame.Vector2(lane_x(lane, self.image), -self.image.get_height())

class down_obstacle:
    def __init__(self, lane):
        self.lane = lane
        self.image = assets["down_obstacle"]
        self.pos = pygame.Vector2(lane_x(lane, self.image), -self.image.get_height())

class train:
    def __init__(self, lane):
        self.lane = lane
        if lane == 0:
            lane_correct = 0
        elif lane == 1:
            lane_correct = 2
        else:
            lane_correct = 3        
        self.image = assets["train_wagon"]
        self.pos = pygame.Vector2(LANE_X[lane] - self.image.get_width() // 2 + lane_correct, -self.image.get_height())

class train_with_ramp:
    def __init__(self, lane):
        self.lane = lane
        if lane == 0:
            lane_correct = 0
        elif lane == 1:
            lane_correct = 2
        else:
            lane_correct = 3        
        self.image = assets["train_with_ramp"]
        self.pos = pygame.Vector2(LANE_X[lane] - self.image.get_width() // 2 + lane_correct, -self.image.get_height())

class concat_train:
    def __init__(self, lane, start_with_ramp=False, length=3):
        self.lane = lane
        if lane == 0:
            lane_correct = 0
        elif lane == 1:
            lane_correct = 2
        else:
            lane_correct = 3
        self.train_half = 6
        self.start_with_ramp = start_with_ramp
        self.length = max(3, length)
        if start_with_ramp:
            self.train = [train_with_ramp(lane)]
        else:
            self.train = [train(lane)]
        self.pos = pygame.Vector2(LANE_X[lane] - self.train_half + lane_correct, -self.train[0].image.get_height())
        for _ in range(self.length - 1):
            self.train.append(train(lane))
        self.sync_wagons()

    def sync_wagons(self):
        # Snap the train once so all wagons stay joined as they enter the screen.
        lead_y = math.floor(self.pos.y)
        offset = 0
        for wagon in self.train:
            if wagon is not self.train[0]:
                offset += wagon.image.get_height()
            wagon.pos.update(self.pos.x, lead_y - offset)
        self.tail_y = self.pos.y - offset  # Keep fractional spacing between sections.

    def overlaps_sprite(self, image, pos):
        return any(
            sprites_overlap(image, pos, wagon.image, wagon.pos)
            for wagon in self.train
        )

    def collides_with(self, player, player_on_train):
        if player_on_train:
            return False
        return any(
            isinstance(wagon, train)
            and player_obstacle_overlap(player, wagon.image, wagon.pos)
            for wagon in self.train
        )

class coin:
    def __init__(self, lane):
        self.lane = lane
        if lane == 0:
            lane_correct = 0
        elif lane == 1:
            lane_correct = 2
        else:
            lane_correct = 3   
        self.image = assets["coin"]
        self.pos = pygame.Vector2(LANE_X[lane] - self.image.get_width() // 2 + lane_correct, -self.image.get_height())
        self.inverted_color = False

class shoe:
    def __init__(self, lane):
        self.lane = lane
        if lane == 0:
            lane_correct = 0
        elif lane == 1:
            lane_correct = 1
        else:
            lane_correct = 3  
        self.image = assets["shoe"]
        self.pos = pygame.Vector2(LANE_X[lane] - self.image.get_width() // 2 + lane_correct, -self.image.get_height())
        self.inverted_color = False

class ghost:
    def __init__(self, lane):
        self.lane = lane
        if lane == 0:
            lane_correct = 0
        elif lane == 1:
            lane_correct = 1
        else:
            lane_correct = 3 
        self.image = assets["ghost"]
        self.pos = pygame.Vector2(LANE_X[lane] - self.image.get_width() // 2 + lane_correct, -self.image.get_height())
        self.inverted_color = False

# The C build includes the same rows as a string array. See patterns.inc
# for lane symbols and the spacing rules for multi-row trains.
PATTERNS = [
    line.strip('",').split()
    for line in Path(__file__).with_name("patterns.inc").read_text().splitlines()
    if line.startswith('"')
]


class Track:
    def __init__(self):
        self.bag = []
        self.rows = []
        self.level = 0
        self.sections = 0
        self.until_row = 0
        self.powerup_after = 8

    def start_section(self, elapsed):
        level = sum(elapsed >= threshold for threshold in (12, 30, 55))
        if not self.bag or self.level != level:
            self.level = level
            self.bag = [
                rows for tier, *rows in PATTERNS
                if level - 1 <= int(tier) <= level
            ]
        pick = random.randrange(len(self.bag))
        self.bag[pick], self.bag[-1] = self.bag[-1], self.bag[pick]
        self.rows = self.bag.pop()
        self.mirror = random.choice((False, True))
        self.swap_actions = random.choice((False, True))
        self.spacing = 46 - 2 * level + random.randrange(3)
        self.sections += 1

    def advance(self, distance, elapsed, obstacles, coins, addons):
        self.until_row -= distance
        if self.until_row > 0:
            return
        if not self.rows:
            self.start_section(elapsed)
        row = self.rows.pop(0)
        if self.mirror:
            row = row[::-1]
        # Spread the lane fronts without squeezing the next move by more than 8 px.
        lead = random.randrange(3)
        middle = (lead + 1 + random.randrange(2)) % 3
        stagger = [0, 0, 0]
        stagger[middle] = 3 + random.randrange(2)
        stagger[3 - lead - middle] = 8 - random.randrange(3)
        for lane, tile in enumerate(row):
            if tile == ".":
                continue
            if tile == "o":
                if elapsed >= self.powerup_after and random.randrange(10) == 0:
                    obj = random.choice((shoe, ghost))(lane)
                    self.powerup_after = elapsed + 8
                    addons.append(obj)
                else:
                    obj = coin(lane)
                    coins.append(obj)
            elif tile in "JD":
                jump = (tile == "J") != self.swap_actions
                obj = down_obstacle(lane) if jump else up_obstacle(lane)
                obstacles.append(obj)
            else:
                ramp = tile == "R"
                obj = concat_train(lane, ramp, 4 if ramp else int(tile))
                obstacles.append(obj)
            obj.pos.y -= self.until_row + stagger[lane]
            if isinstance(obj, concat_train):
                obj.sync_wagons()

        if self.rows:
            self.until_row += self.spacing
        else:
            # Even the longest trailing train must clear before the next section.
            tail = min([0] + [
                obj.tail_y if isinstance(obj, concat_train) else obj.pos.y
                for obj in obstacles
            ])
            self.until_row = -tail + 56 - 4 * self.level + random.randrange(9)
            if self.sections % 4 == 0:
                self.until_row += 30


def reset_game():
    global player, obstacles, coins, addons, speed, track
    global coins_collected_game, runtime_seconds, action_duration, last_tick, phase
    obstacles, coins, addons = [], [], []
    track = Track()
    track.advance(0, 0, obstacles, coins, addons)
    player = Player(1)
    speed = 1.0
    coins_collected_game = 0
    runtime_seconds = 0.0
    action_duration = 0
    last_tick = time.perf_counter_ns()
    phase = 0


def player_is_on_train(player, obstacles):
    roof_jump = player.state == "jumping" and (
        player.jump_started_on_train or player.addon_shoe is not None
    )
    for obstacle in obstacles:
        if not isinstance(obstacle, concat_train) or obstacle.lane != player.lane:
            continue
        lead = obstacle.train[0]
        if obstacle is player.riding_train or roof_jump:
            boarded = obstacle.overlaps_sprite(player.image, player.pos)
        else:
            boarded = obstacle.start_with_ramp and sprites_overlap(
                player.image, player.pos, lead.image, lead.pos
            )
        if boarded:
            player.riding_train = obstacle
            return True

    player.riding_train = None
    return False

def draw_menu_message(lines, coin_text):
    canvas.fill("black")
    coin_image = invert_sprite(assets["coin"])
    total_height = len(lines) * 9 + coin_image.get_height()
    y = (canvas.get_height() - total_height) // 2 - 16
    for line in lines:
        draw_text(-1, y, line, "white")
        y += 9

    text_width = len(coin_text) * 4 - 1
    x = (canvas.get_width() - coin_image.get_width() - 1 - text_width) // 2
    canvas.blit(coin_image, (x, y))
    draw_text(x + coin_image.get_width() + 1, y, coin_text, "white")
    image = invert_sprite(assets["start_train_wagon"])
    canvas.blit(image, image.get_rect(midbottom=(12, canvas.get_height())))


def menu_wait(is_start, elapsed, collected):
    time_text = f"TIME: {elapsed}"
    coin_text = f": {collected}"
    if is_start:
        draw_menu_message(("PRESS UP", "TO START", "BEST SCORES", time_text), coin_text)
    else:
        draw_menu_message(("GAME OVER", "RELEASE", "BUTTONS", time_text), coin_text)

    restart_keys = (pygame.K_UP, pygame.K_RETURN)
    ready = is_start
    released_since = pygame.time.get_ticks()
    while running:
        for key, is_new in get_events(in_menu=True):
            if key in restart_keys or (is_start and key == pygame.K_w):
                if ready and is_new:
                    return
                released_since = pygame.time.get_ticks()
        if not running:
            return
        if (not ready and not any(key in restart_keys for _, key in held_keys)
                and pygame.time.get_ticks() - released_since >= RESTART_RELEASE_MS):
            ready = True
            draw_menu_message(("GAME OVER", "PRESS UP", "TO RESTART", time_text), coin_text)
        present()
        clock.tick(TARGET_FPS)


def end_menu(runtime_seconds):
    global time_highscore_save, coin_highscore_save
    elapsed_seconds = int(runtime_seconds)
    if elapsed_seconds > time_highscore_save:
        time_highscore_save = elapsed_seconds
        save_highscore(TIME_SCORE_FILE, time_highscore_save)
    if coins_collected_game > coin_highscore_save:
        coin_highscore_save = coins_collected_game
        save_highscore(COIN_SCORE_FILE, coin_highscore_save)
    menu_wait(False, elapsed_seconds, coins_collected_game)
    if running:
        reset_game()


def handle_events():
    global action_duration
    for key, is_new_press in get_events():
        if key in (pygame.K_w, pygame.K_UP):
            if is_new_press or player.state != "jumping":
                player.jump()
                action_duration = ACTION_DURATION_FRAMES
        elif key in (pygame.K_s, pygame.K_DOWN, pygame.K_RETURN):
            if is_new_press or player.state != "dodging":
                player.dodge()
                action_duration = ACTION_DURATION_FRAMES
        elif is_new_press and key in (pygame.K_a, pygame.K_LEFT, pygame.K_d, pygame.K_RIGHT):
            lane = player.lane + (-1 if key in (pygame.K_a, pygame.K_LEFT) else 1)
            if not 0 <= lane <= 2:
                end_menu(runtime_seconds)
                continue
            player.lane = lane
            player.pos.x = lane_x(lane, player.image)
            player.previous_lane = lane


def update_game(dt):
    global runtime_seconds, speed, action_duration, coins_collected_game, obstacles, coins
    runtime_seconds += dt
    speed = min(
        MAX_GAME_SPEED,
        speed + (MAX_GAME_SPEED - 1.0) * dt / SPEED_RAMP_SECONDS,
    )

    if action_duration == 0:
        player.state = "normal"
        player.image = assets["normal_character"]
        player.pos.x = lane_x(player.lane, player.image)

    distance = BASE_SCROLL_SPEED * speed * dt
    for obj in obstacles + coins + addons:
        obj.pos.y += distance
        if isinstance(obj, concat_train):
            obj.sync_wagons()
    track.advance(distance, runtime_seconds, obstacles, coins, addons)

    obstacles = [
        obstacle for obstacle in obstacles
        if (obstacle.tail_y if isinstance(obstacle, concat_train) else obstacle.pos.y) < 128
    ]
    coins = [coin_obj for coin_obj in coins if coin_obj.pos.y < 128]
    for coin_obj in coins[:]:
        if player.lane != coin_obj.lane:
            continue
        if sprites_overlap(player.image, player.pos, coin_obj.image, coin_obj.pos):
            coins_collected_game += 1
            coins.remove(coin_obj)

    for addon in addons[:]:
        if addon.pos.y >= 128:
            addons.remove(addon)
            continue
        if player.lane != addon.lane:
            continue
        if sprites_overlap(player.image, player.pos, addon.image, addon.pos):
            if isinstance(addon, shoe) and player.addon_shoe is None:
                player.addon_shoe = POWERUP_DURATION_FRAMES
            elif isinstance(addon, ghost) and player.addon_ghost is None:
                player.addon_ghost = POWERUP_DURATION_FRAMES
            addons.remove(addon)

    player.on_train = player_is_on_train(player, obstacles)
    player.previous_lane = player.lane

    for obstacle in obstacles:
        if player.lane != obstacle.lane:
            continue

        if isinstance(obstacle, concat_train):
            collision = obstacle.collides_with(player, player.on_train)
        else:
            collision = player_obstacle_overlap(player, obstacle.image, obstacle.pos) and (
                not (isinstance(obstacle, down_obstacle) and player.state == "jumping")
                and not (isinstance(obstacle, up_obstacle) and player.state == "dodging") 
                and not (
                    isinstance(obstacle, up_obstacle)
                    and player.state == "jumping"
                    and player.addon_shoe is not None
                )
            )

        if collision:
            if player.addon_ghost is not None:
                player.addon_ghost = None
                obstacles.remove(obstacle)
                break
            return False

    if action_duration > 0:
        action_duration -= 1
    if player.addon_ghost is not None:
        player.addon_ghost -= 1
        if player.addon_ghost <= 0:
            player.addon_ghost = None
    if player.addon_shoe is not None:
        player.addon_shoe -= 1
        if player.addon_shoe <= 0:
            player.addon_shoe = None
    return True


def draw_game():
    canvas.fill("white")
    for divider in LANE_DIVIDERS:
        pygame.draw.line(canvas, (0, 0, 0), (divider, 0), (divider, 128), 1)

    train_rects = []
    for obstacle in obstacles:
        if isinstance(obstacle, concat_train):
            for wagon in obstacle.train:
                train_rects.append(wagon.image.get_rect(topleft=wagon.pos))
                canvas.blit(wagon.image, wagon.pos)
        else:
            canvas.blit(obstacle.image, obstacle.pos)

    blit_sprite_on_train(player, train_rects)
    for addon in addons:
        blit_sprite_on_train(addon, train_rects)
    for coin_obj in coins:
        blit_sprite_on_train(coin_obj, train_rects)
    draw_hud(player)


menu_wait(True, time_highscore_save, coin_highscore_save)
if running:
    reset_game()

while running:
    handle_events()
    if not running:
        break

    # Keep fractional ticks across frames and limit catch-up after a stall.
    now = time.perf_counter_ns()
    elapsed = min(now - last_tick, MAX_CATCHUP_MS * 1_000_000)
    last_tick = now
    steps, phase = divmod(phase + elapsed * TARGET_FPS, 1_000_000_000)
    if not steps:
        pygame.time.wait(math.ceil((1_000_000_000 - phase) / (TARGET_FPS * 1_000_000)))
        continue

    for _ in range(steps):
        if not update_game(1 / TARGET_FPS):
            end_menu(runtime_seconds)
            break
    if not running:
        break
    draw_game()
    present()

if oled_display is not None:
    oled_display.close()
hat_poll_stop.set()
if hat_poll_thread is not None:
    hat_poll_thread.join()
for button in hat_inputs.values():
    button.deinit()
pygame.quit()
