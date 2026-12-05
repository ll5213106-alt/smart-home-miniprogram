/*
 * smart_home_mqtt_v3.ino -- smart home board with two modes: HOME and MUSIC
 *
 * Why two modes: D6/D7/D8 go through jumpers J1/J2/J3. Each jumper connects the
 * pin either to a relay (AC / fan / light) or to an MP3 trigger input.
 * The program cannot see the jumpers, so YOU choose the mode and then move them.
 *   (schematic) J1: pin1 AIR - pin2 D6 - pin3 A2
 *               J2: pin1 FAN - pin2 D7 - pin3 A3
 *               J3: pin1 LGT - pin2 D8 - pin3 A4
 *               D5 -> A1 always (no jumper)
 *
 * HOME mode  (J1 J2 J3 on the relay side):
 *   KEY1 short: all off -> AC -> fan -> light -> all off ...
 *   KEY2 short: play track 1 (A1 = D5)
 * MUSIC mode (J1 J2 on the voice side, J3 see MUSIC_TRACKS):
 *   relays are not used, KEY1 short: next track and play it, KEY2 short: play current track again
 *   track 1 = A1/D5, track 2 = A2/D6, track 3 = A3/D7, track 4 = A4/D8 (only if MUSIC_TRACKS is 4)
 * KEY2 long press (2 s): switch HOME <-> MUSIC. Everything is turned off first.
 * The mode is saved in EEPROM, so it is kept after a reset.
 *
 * MQTT (broker.emqx.io:1883 by default), set TOPIC_PREFIX to match the mini program:
 *   <prefix>/cmd         in : off | ac | fan | light | voice | get   (ac/fan/light refused in MUSIC mode)
 *   <prefix>/state       out: retained '0'..'3' (0 all off, 1 AC, 2 fan, 3 light)
 *   <prefix>/online      out: retained '1', LWT '0'
 *   <prefix>/mode/cmd    in : home | music | get
 *   <prefix>/mode/state  out: retained 'home' or 'music'
 *   <prefix>/music/cmd   in : play | play:N | stop | toggle | get
 *   <prefix>/music/state out: retained JSON {"mode":"music","playing":0,"track":1,"tracks":3,"caps":"play"}
 *
 * OLED (SH1106 128x64, I2C D1=SCL D2=SDA): 4 lines, mode + state + what the keys do.
 * Board: NodeMCU 1.0 (ESP-12E). Libraries: U8g2, PubSubClient.
 */
#include <U8g2lib.h>
#include <ESP8266WiFi.h>
#include <PubSubClient.h>
#include <EEPROM.h>
#include "u8g2_font_home_cn.h"

/* ---- WiFi / MQTT config: fill in your own WiFi (2.4 GHz only) ---- */
#define WIFI_SSID     "YOUR_WIFI_SSID"
#define WIFI_PASS     "YOUR_WIFI_PASSWORD"
#define MQTT_HOST     "broker.emqx.io"
#define MQTT_PORT     1883
#define TOPIC_PREFIX  "YOUR_TOPIC_PREFIX"
#define TOPIC_CMD     TOPIC_PREFIX "/cmd"
#define TOPIC_STATE   TOPIC_PREFIX "/state"
#define TOPIC_ONLINE  TOPIC_PREFIX "/online"
#define TOPIC_MODE_CMD    TOPIC_PREFIX "/mode/cmd"
#define TOPIC_MODE_STATE  TOPIC_PREFIX "/mode/state"
#define TOPIC_MUSIC_CMD   TOPIC_PREFIX "/music/cmd"
#define TOPIC_MUSIC_STATE TOPIC_PREFIX "/music/state"

/* ---- config: flip these if the real board behaves differently ---- */
#define RELAY_ACTIVE_LEVEL HIGH   /* relay IN level that turns the relay ON; use LOW if relays are inverted */
#define KEY1_MODE          1      /* 0: INPUT (external 10k pull-up to 3.3V fitted)
                                     1: charge-then-read (no resistor needed, default)
                                     2: OUTPUT HIGH then read (old group trick, shorts pin while pressed) */
#define MUSIC_TRACKS       3      /* 3: J3 stays on the light side (safe default).
                                     4: J3 also on the voice side, D8 plays track 4 (UNTESTED: D8 must be LOW at boot,
                                        if the board does not start or upload fails, move J3 back and use 3) */
#define MP3_PULSE_MS       100    /* LOW time on an A pin. Pulse-type module: 100. Hold-type: clip length, e.g. 9800 */
#define MUSIC_SHOW_MS      9000   /* how long 'playing' is shown (no BUSY pin is read, so this is a guess) */
#define MP3_HOLD_TO_PLAY   0      /* 1 only if verified: module plays while the pin is LOW and stops on release */
#define MP3_IDLE_HIGHZ     1      /* 1: idle A1/A2/A3 as INPUT (module pull-up keeps them high); 0: idle OUTPUT HIGH */
#define LONG_PRESS_MS      2000   /* KEY2 held this long switches the mode */
#define HINT_SHOW_MS       5000   /* jumper hint screen after a mode switch */
#define DEBOUNCE_MS        30
#define RELAY_INACTIVE_LEVEL (RELAY_ACTIVE_LEVEL == HIGH ? LOW : HIGH)

/* ---- pins ---- */
#define PIN_KEY1   D0   /* GPIO16, key to GND */
#define PIN_KEY2   D3   /* GPIO0, key to GND, do not hold during power-up */
#define PIN_MP3_A1 D5   /* GPIO14, direct to MP3 module A1 */
#define PIN_AC     D6   /* GPIO12, J1: relay K1 (AIR) or MP3 A2 */
#define PIN_FAN    D7   /* GPIO13, J2: relay K2 (FAN) or MP3 A3 */
#define PIN_LIGHT  D8   /* GPIO15, J3: relay K3 (LGT) or MP3 A4, must be LOW at boot */

#define MODE_HOME  0
#define MODE_MUSIC 1
#define EEPROM_MAGIC 0xA5

/* 16 px font: 4 lines, baselines 13 / 29 / 45 / 61 */
#define Y_L1 13
#define Y_L2 29
#define Y_L3 45
#define Y_L4 61

U8G2_SH1106_128X64_NONAME_1_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);

int boardMode = MODE_HOME;   /* HOME or MUSIC */
int load = 0;                /* HOME: 0 = all off, 1 = AC, 2 = fan, 3 = light */
int track = 1;               /* MUSIC: current track 1..trackCount() */
bool needDraw = true;
bool showHint = false;
unsigned long hintStartMs = 0;

/* debounced key, stable is the clean level */
struct Key {
  int pin;
  int stable;
  int lastRaw;
  unsigned long changeMs;
};
Key key1 = {PIN_KEY1, HIGH, HIGH, 0};
Key key2 = {PIN_KEY2, HIGH, HIGH, 0};
unsigned long key2DownMs = 0;
bool key2LongDone = true;    /* true until a real press starts, so a key held at boot does nothing */

/* D0 (GPIO16) has no pull-up. In mode 1 we charge the pin HIGH for a moment,
   switch it back to input and read it: a pressed key pulls it LOW at once. */
int readKey1Raw() {
#if KEY1_MODE == 1
  digitalWrite(PIN_KEY1, HIGH);
  pinMode(PIN_KEY1, OUTPUT);
  delayMicroseconds(1);
  pinMode(PIN_KEY1, INPUT);
  delayMicroseconds(3);
#endif
  return digitalRead(PIN_KEY1);
}

/* returns true when the stable level has changed */
bool keyChanged(Key &k) {
  int raw = (k.pin == PIN_KEY1) ? readKey1Raw() : digitalRead(k.pin);
  unsigned long now = millis();
  if (raw != k.lastRaw) {
    k.lastRaw = raw;
    k.changeMs = now;
  }
  if (now - k.changeMs >= DEBOUNCE_MS && raw != k.stable) {
    k.stable = raw;
    return true;
  }
  return false;
}

WiFiClient net;
PubSubClient mqtt(net);
unsigned long lastMqttTryMs = 0;
bool needPublish = true;
bool needModePublish = true;
bool needMusicPublish = true;

/* MP3 pulse state (non-blocking) */
int pulsePin = -1;           /* pin held LOW right now, -1 = none */
unsigned long pulseStartMs = 0;
bool musicPlaying = false;
unsigned long musicStartMs = 0;

int trackCount() {
  if (boardMode == MODE_MUSIC) return MUSIC_TRACKS;
  return 1;
}

int trackPin(int t) {
  if (t == 2) return PIN_AC;
  if (t == 3) return PIN_FAN;
  if (t == 4) return PIN_LIGHT;
  return PIN_MP3_A1;
}

/* idle level for an MP3 trigger line (HIGH = not playing) */
void mp3Idle(int pin) {
  if (pin == PIN_LIGHT) {
    /* D8 has a pull-down on the NodeMCU, high-Z would read LOW and trigger A4 */
    digitalWrite(pin, HIGH);
    pinMode(pin, OUTPUT);
    return;
  }
#if MP3_IDLE_HIGHZ
  pinMode(pin, INPUT);
#else
  digitalWrite(pin, HIGH);
  pinMode(pin, OUTPUT);
#endif
}

void setRelay(int pin, bool on) {
  digitalWrite(pin, on ? RELAY_ACTIVE_LEVEL : RELAY_INACTIVE_LEVEL);
  pinMode(pin, OUTPUT);
}

/* set D6/D7/D8 for the current mode and load */
void applyPins() {
  if (boardMode == MODE_HOME) {
    /* only one load can be on: each line is off unless it is the current load */
    setRelay(PIN_AC, load == 1);
    setRelay(PIN_FAN, load == 2);
    setRelay(PIN_LIGHT, load == 3);
  } else {
    mp3Idle(PIN_AC);
    mp3Idle(PIN_FAN);
    if (MUSIC_TRACKS >= 4) mp3Idle(PIN_LIGHT);
    else setRelay(PIN_LIGHT, false);   /* J3 stays on the light side: keep the light off */
  }
}

void setLoad(int n) {
  load = n;
  applyPins();
  needDraw = true;
  needPublish = true;
  Serial.print(F("load=")); Serial.println(load);
}

void endPulse() {
  if (pulsePin >= 0) {
    mp3Idle(pulsePin);
    pulsePin = -1;
  }
}

void playTrack(int t) {
  if (pulsePin >= 0 || t < 1 || t > trackCount()) {
    needMusicPublish = true;           /* ignored (pulse running or not reachable): resend the real state */
    return;
  }
  track = t;
  pulsePin = trackPin(t);
  digitalWrite(pulsePin, LOW);
  pinMode(pulsePin, OUTPUT);
  pulseStartMs = millis();
  musicPlaying = true;
  musicStartMs = pulseStartMs;
  needMusicPublish = true;
  needDraw = true;
  Serial.print(F("play track ")); Serial.println(t);
}

/* stop: release the pin early (only cuts the sound on a hold-type module) */
void stopMusic() {
  if (!MP3_HOLD_TO_PLAY) return;       /* a pulse-type module cannot be stopped */
  endPulse();
  if (musicPlaying) {
    musicPlaying = false;
    needMusicPublish = true;
    needDraw = true;
  }
}

void saveMode() {
  EEPROM.write(0, EEPROM_MAGIC);
  EEPROM.write(1, boardMode);
  EEPROM.commit();
}

void loadMode() {
  boardMode = MODE_HOME;
  if (EEPROM.read(0) == EEPROM_MAGIC && EEPROM.read(1) == MODE_MUSIC) boardMode = MODE_MUSIC;
}

/* switch mode: everything off first, then set the pins of the new mode */
void setBoardMode(int m) {
  if (m == boardMode) {
    needModePublish = true;
    return;
  }
  endPulse();
  musicPlaying = false;
  load = 0;
  applyPins();                         /* relays off in the old mode */
  boardMode = m;
  track = 1;
  applyPins();
  saveMode();
  showHint = true;
  hintStartMs = millis();
  needDraw = true;
  needPublish = true;
  needModePublish = true;
  needMusicPublish = true;
  Serial.println(boardMode == MODE_MUSIC ? F("mode=music") : F("mode=home"));
}

/* ---- OLED ---- */
void drawHome() {
  u8g2.setCursor(0, Y_L1);
  u8g2.print("[家居]");
  if (load == 1) u8g2.print("空调开");
  else if (load == 2) u8g2.print("风扇开");
  else if (load == 3) u8g2.print("电灯开");
  else u8g2.print("全关");
  u8g2.setCursor(0, Y_L2); u8g2.print("KEY1 切换电器");
  u8g2.setCursor(0, Y_L3); u8g2.print("KEY2 播放语音");
  u8g2.setCursor(0, Y_L4); u8g2.print("长按KEY2换模式");
}

void drawMusic() {
  u8g2.setCursor(0, Y_L1);
  u8g2.print("[音乐]第");
  u8g2.print(track);
  u8g2.print("首");
  if (musicPlaying) u8g2.print(" 播放");
  u8g2.setCursor(0, Y_L2); u8g2.print("KEY1 下一首");
  u8g2.setCursor(0, Y_L3); u8g2.print("KEY2 重播本首");
  u8g2.setCursor(0, Y_L4); u8g2.print("长按KEY2换模式");
}

/* shown for a few seconds after a switch: where the jumpers must go */
void drawHint() {
  if (boardMode == MODE_MUSIC) {
    u8g2.setCursor(0, Y_L1); u8g2.print("已切到音乐模式");
    u8g2.setCursor(0, Y_L2); u8g2.print("J1 J2 插到语音侧");
    u8g2.setCursor(0, Y_L3);
    if (MUSIC_TRACKS >= 4) u8g2.print("J3 也插到语音侧");
    else u8g2.print("J3 留在电灯侧");
    u8g2.setCursor(0, Y_L4); u8g2.print("可播第1-"); u8g2.print(MUSIC_TRACKS); u8g2.print("首");
  } else {
    u8g2.setCursor(0, Y_L1); u8g2.print("已切到家居模式");
    u8g2.setCursor(0, Y_L2); u8g2.print("J1 J2 插回电器侧");
    u8g2.setCursor(0, Y_L3);
    if (MUSIC_TRACKS >= 4) u8g2.print("J3 插回电灯侧");
    else u8g2.print("J3 留在电灯侧");
    u8g2.setCursor(0, Y_L4); u8g2.print("可播第1首");
  }
}

void drawScreen() {
  u8g2.firstPage();
  do {
    u8g2.setFont(u8g2_font_home_cn);   /* 16 px: 8 Chinese or 16 ASCII chars per line */
    if (showHint) drawHint();
    else if (boardMode == MODE_MUSIC) drawMusic();
    else drawHome();
  } while (u8g2.nextPage());
}

/* ---- MQTT ---- */
bool publishState() {
  char buf[2] = {(char)('0' + load), 0};
  return mqtt.publish(TOPIC_STATE, buf, true);
}

bool publishMode() {
  return mqtt.publish(TOPIC_MODE_STATE, boardMode == MODE_MUSIC ? "music" : "home", true);
}

bool publishMusic() {
  char buf[100];
  snprintf(buf, sizeof(buf), "{\"mode\":\"%s\",\"playing\":%d,\"track\":%d,\"tracks\":%d,\"caps\":\"%s\"}",
           boardMode == MODE_MUSIC ? "music" : "home", musicPlaying ? 1 : 0, track, trackCount(),
           MP3_HOLD_TO_PLAY ? "play,stop" : "play");
  return mqtt.publish(TOPIC_MUSIC_STATE, buf, true);
}

void applyCommand(const char *cmd) {
  if (strcmp(cmd, "off") == 0) {
    /* MUSIC: relays are already off, do not touch D6/D7/D8 (a track pulse may be running) */
    if (boardMode == MODE_MUSIC) needPublish = true;
    else setLoad(0);
    return;
  }
  if (strcmp(cmd, "voice") == 0) { playTrack(1); return; }
  if (strcmp(cmd, "get") == 0) { needPublish = true; needModePublish = true; return; }
  int n = 0;
  if (strcmp(cmd, "ac") == 0) n = 1;
  else if (strcmp(cmd, "fan") == 0) n = 2;
  else if (strcmp(cmd, "light") == 0) n = 3;
  else return;
  if (boardMode == MODE_MUSIC) {
    /* relay lines are wired to the MP3 module now: refuse and tell the page again */
    Serial.println(F("refused: music mode"));
    needPublish = true;
    needModePublish = true;
    return;
  }
  setLoad(n);
}

void applyModeCommand(const char *cmd) {
  if (strcmp(cmd, "home") == 0) setBoardMode(MODE_HOME);
  else if (strcmp(cmd, "music") == 0) setBoardMode(MODE_MUSIC);
  else if (strcmp(cmd, "get") == 0) needModePublish = true;
}

void applyMusicCommand(const char *cmd) {
  if (strcmp(cmd, "play") == 0) playTrack(track);
  else if (strncmp(cmd, "play:", 5) == 0) {
    int t = atoi(cmd + 5);
    if (t >= 1 && t <= trackCount()) playTrack(t);
    else needMusicPublish = true;      /* not reachable in this mode: resend tracks */
  }
  else if (strcmp(cmd, "stop") == 0) stopMusic();
  else if (strcmp(cmd, "toggle") == 0) {
    /* a pulse-type module cannot stop, so toggle just plays again */
    if (musicPlaying && MP3_HOLD_TO_PLAY) stopMusic();
    else playTrack(track);
  }
  else if (strcmp(cmd, "get") == 0) needMusicPublish = true;
}

void onMqttMessage(char *topic, byte *payload, unsigned int len) {
  char cmd[12];
  if (len >= sizeof(cmd)) return;
  memcpy(cmd, payload, len);
  cmd[len] = 0;
  Serial.print(topic); Serial.print(F(" <- ")); Serial.println(cmd);
  if (strcmp(topic, TOPIC_MUSIC_CMD) == 0) applyMusicCommand(cmd);
  else if (strcmp(topic, TOPIC_MODE_CMD) == 0) applyModeCommand(cmd);
  else applyCommand(cmd);
}

/* retry at most every 5 s; connect() itself blocks briefly, keys pause during it */
void keepMqtt() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (mqtt.connected()) {
    mqtt.loop();
    if (needModePublish && publishMode()) needModePublish = false;
    if (needPublish && publishState()) needPublish = false;
    if (needMusicPublish && publishMusic()) needMusicPublish = false;
    return;
  }
  if (pulsePin >= 0) return;           /* no blocking reconnect while a pin is held LOW */
  unsigned long now = millis();
  if (now - lastMqttTryMs < 5000) return;
  lastMqttTryMs = now;
  char id[24];
  snprintf(id, sizeof(id), "esp-%06x", ESP.getChipId());
  Serial.print(F("mqtt connect... "));
  /* LWT: broker sets online=0 (retained) if the board drops */
  if (mqtt.connect(id, TOPIC_ONLINE, 0, true, "0")) {
    Serial.println(F("ok"));
    mqtt.publish(TOPIC_ONLINE, "1", true);
    mqtt.subscribe(TOPIC_CMD);
    mqtt.subscribe(TOPIC_MODE_CMD);
    mqtt.subscribe(TOPIC_MUSIC_CMD);
    needPublish = true;
    needModePublish = true;
    needMusicPublish = true;
  } else {
    Serial.println(mqtt.state());
  }
}

/* ---- keys ---- */
void onKey1Short() {
  if (boardMode == MODE_HOME) {
    setLoad((load + 1) % 4);
  } else {
    int t = track + 1;
    if (t > trackCount()) t = 1;
    playTrack(t);
  }
}

void onKey2Short() {
  if (boardMode == MODE_HOME) playTrack(1);
  else playTrack(track);
}

void handleKeys() {
  unsigned long now = millis();

  if (keyChanged(key1) && key1.stable == LOW) {
    if (showHint) { showHint = false; needDraw = true; }   /* any key closes the hint */
    onKey1Short();
  }

  /* KEY2: short press acts on release, long press switches the mode while held */
  if (keyChanged(key2)) {
    if (key2.stable == LOW) {
      key2DownMs = now;
      key2LongDone = false;
    } else if (!key2LongDone) {
      key2LongDone = true;
      if (showHint) { showHint = false; needDraw = true; }
      onKey2Short();
    }
  }
  if (key2.stable == LOW && !key2LongDone && now - key2DownMs >= LONG_PRESS_MS) {
    key2LongDone = true;
    setBoardMode(boardMode == MODE_HOME ? MODE_MUSIC : MODE_HOME);
  }
}

void setup() {
  EEPROM.begin(4);
  loadMode();

  /* HOME: relays off first, write the off level before enabling the output.
     MUSIC: D6/D7 must never go LOW here (that would play track 2/3), applyPins sets them idle. */
  load = 0;
  if (boardMode == MODE_HOME) {
    digitalWrite(PIN_AC, RELAY_INACTIVE_LEVEL);
    digitalWrite(PIN_FAN, RELAY_INACTIVE_LEVEL);
    pinMode(PIN_AC, OUTPUT);
    pinMode(PIN_FAN, OUTPUT);
  }
  digitalWrite(PIN_LIGHT, RELAY_INACTIVE_LEVEL);
  pinMode(PIN_LIGHT, OUTPUT);
  mp3Idle(PIN_MP3_A1);                 /* idle, a LOW on A1 plays */
  applyPins();

#if KEY1_MODE == 2
  digitalWrite(PIN_KEY1, HIGH);
  pinMode(PIN_KEY1, OUTPUT);
#else
  pinMode(PIN_KEY1, INPUT);
#endif
  pinMode(PIN_KEY2, INPUT_PULLUP);

  Serial.begin(115200);
  Serial.println();
  Serial.println(F("[smart_home_mqtt_v3] start"));
  Serial.println(boardMode == MODE_MUSIC ? F("mode=music") : F("mode=home"));

  u8g2.begin();
  u8g2.enableUTF8Print();
  u8g2.setBusClock(400000);            /* faster redraw, keys stay responsive */
  key1.stable = key1.lastRaw = readKey1Raw();
  key2.stable = key2.lastRaw = digitalRead(PIN_KEY2);
  needDraw = true;

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);    /* connects in the background */
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMqttMessage);
  mqtt.setSocketTimeout(1);
}

void loop() {
  keepMqtt();
  handleKeys();

  unsigned long now = millis();
  if (pulsePin >= 0 && now - pulseStartMs >= MP3_PULSE_MS) {
    endPulse();
  }
  if (musicPlaying && pulsePin < 0 && now - musicStartMs >= MUSIC_SHOW_MS) {
    musicPlaying = false;
    needMusicPublish = true;
    needDraw = true;
  }
  if (showHint && now - hintStartMs >= HINT_SHOW_MS) {
    showHint = false;
    needDraw = true;
  }

  if (needDraw) {
    needDraw = false;
    drawScreen();
  }
}
