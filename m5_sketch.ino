#include <M5Unified.h>
#include <math.h>
#include <WiFi.h>
#include <HTTPClient.h>

M5Canvas canvas(&M5.Display);   // ちらつき防止: 裏で描いてから一気に表示する

// ================= 設定（ここを変えて調整） =================
static const char*    WIFI_SSID = "ここにWi-Fi名";        // 2.4GHzのWi-Fiだけ使えます
static const char*    WIFI_PASS = "ここにパスワード";
static const char*    MAC_HOST  = "192.168.0.10";         // MacのIPアドレス（ターミナルで ipconfig getifaddr en0）
static const int      MAC_PORT  = 5055;                   // Mac側サーバーのポート

static const uint8_t  BRIGHTNESS      = 120;     // 画面の明るさ 0〜255
static const uint32_t ACTION_INTERVAL = 10000;   // 動く間隔(ミリ秒)
static const uint32_t FIRST_ACTION    = 3000;    // 電源を入れて最初に動くまで(ミリ秒)
static const uint32_t HOP_MS          = 380;     // 1ジャンプの長さ(ミリ秒)
static const float    SCALE_BIG       = 0.55f;   // 普通の大きさ
static const float    SCALE_SMALL     = 0.32f;   // 小さくなったときの大きさ
static const int      GROUND          = 232;     // 地面の高さ
static const uint8_t  BG_R = 165, BG_G = 203, BG_B = 220;   // 背景色
static const uint32_t TOUCH_HOLD_MS   = 1000;    // 触ったあと、にっこりしている時間
static const uint32_t HEART_LIFE_MS   = 1400;    // ハートが消えるまでの時間
static const uint32_t BLINK_NORMAL    = 4200;    // 普段のまばたき間隔
static const uint32_t BLINK_ASK       = 1300;    // お悩み相談中のまばたき間隔
static const uint32_t SHOW_MS         = 7000;    // (Wi-Fiなしの見本)返事を見せる時間
static const uint32_t SHOW_AI_MS      = 14000;   // AIの返事を見せる時間
static const uint32_t SHOW_DANGER_MS  = 14000;   // あぶない言葉のときの返事を見せる時間

// ---- 録音の設定 ----
static const int      SAMPLE_RATE = 16000;       // Whisperは16kHzが基本
static const int      CHUNK       = 1600;        // 1回に録音する数(0.1秒ぶん)
static const int      REC_MAX_SEC = 8;           // 最長の録音時間(秒)
static const int      MAX_CHUNKS  = REC_MAX_SEC * SAMPLE_RATE / CHUNK;
static const uint32_t REC_MIN_MS  = 1500;        // この時間たつまでは、タップしても止まらない
static const int      MIN_PEAK    = 150;         // これより小さい音しかなければ「聞こえなかった」にする
static const uint8_t  MIC_GAIN    = 16;          // マイクの感度。小さく録れるなら 24〜48 に
static const uint32_t PING_EVERY  = 20000;       // Macとつながっているか確かめる間隔(ミリ秒)

static const int MODE_WANDER = 0;   // かってに動く
static const int MODE_ASK    = 1;   // お悩み相談（左ボタン）
static const int MODE_DRESS  = 2;   // 着せ替え（右ボタン）

// ================= 見本の返事（Wi-Fiなしのとき用）と、あぶないときの案内 =================
static const char* MSG_CHAT    = "アプリでお話ししよ？";
static const char* MSG_CONSULT = "アプリで詳しく相談に乗るね";
static const char* MSG_DANGER  = "ひとりで抱えないでね。いま話せる窓口があるよ";
static const char* MSG_HOTLINE = "よりそいホットライン 0120-279-338(24時間・無料)";

enum AskState { A_IDLE, A_REC, A_THINK, A_REPLY };
enum Kind     { K_NONE, K_CHAT, K_CONSULT, K_DANGER };

// 「話す」ボタンの場所
static const int BTN_X = 100, BTN_Y = 186, BTN_W = 120, BTN_H = 46;

static uint16_t BG, SHADOW, HEART_COL, BLUSH_COL, TEXT_COL, TEXT_SH;
static uint16_t BTN_COL, BTN_SEL, RIBBON_COL, RIBBON_DK, BOW_COL, BOW_DK, TALK_COL;

// ================= 状態 =================
static float    curX = 160, curScale = SCALE_BIG;
static float    dispX = 160, dispS = SCALE_BIG;
static float    groundY = GROUND;
static int      face = 1, dirMove = 1;
static bool     acting = false, returning = false;
static uint32_t nextAt, actStart, actDur;
static float    startX, endX, startScale, endScale;
static int      hops;
static uint32_t touchUntil = 0, lastSpawn = 0;
static int      mode = MODE_WANDER;
static int      outfit = 0;
static float    tilt = 0;

static int      askState = A_IDLE;
static int      kind = K_NONE;
static uint32_t replyUntil = 0, missUntil = 0, errUntil = 0, lastPing = 0;
static String   heardText, replyText;
static bool     wifiOK = false, macOK = false;
static int      demoIdx = 0;

// 録音
static int16_t* recBuf = nullptr;
static int      recIdx = 0, recTotal = MAX_CHUNKS, levelNow = 0;
static uint32_t recStart = 0;

// 送信（別タスクでやるので、待っている間もキャラは動き続ける）
static volatile int sendState = 0;       // 0=なし 1=送信中 2=成功 3=失敗
static volatile int resKind = K_NONE;
static String       resHeard, resShort;
static size_t       sendBytes = 0;

// ================= ハート =================
struct Heart { float x0, y0, phase, size; uint32_t born; bool active; };
static const int NUM_HEARTS = 10;
static Heart hearts[NUM_HEARTS];

static void heartShape(int x, int y, int r, uint16_t c) {
  canvas.fillCircle(x - r, y, r, c);
  canvas.fillCircle(x + r, y, r, c);
  canvas.fillTriangle(x - (int)(1.85f * r), y + r / 3, x + (int)(1.85f * r), y + r / 3,
                      x, y + (int)(2.6f * r), c);
}

static void spawnHeart(float x, float y, uint32_t now) {
  for (int i = 0; i < NUM_HEARTS; i++) {
    if (!hearts[i].active) {
      hearts[i] = { x, y, (float)random(0, 628) / 100.0f, (float)random(5, 9), now, true };
      return;
    }
  }
}

static void drawHearts(uint32_t now) {
  for (int i = 0; i < NUM_HEARTS; i++) {
    if (!hearts[i].active) continue;
    uint32_t age = now - hearts[i].born;
    if (age >= HEART_LIFE_MS) { hearts[i].active = false; continue; }
    float u = (float)age / HEART_LIFE_MS;
    float x = hearts[i].x0 + sinf(age * 0.006f + hearts[i].phase) * 8.0f;
    float y = hearts[i].y0 - age * 0.07f;
    int   r = max(2, (int)(hearts[i].size * (1.0f - 0.5f * u)));
    heartShape((int)x, (int)y, r, HEART_COL);
  }
}

static float smooth(float t) { return t * t * (3 - 2 * t); }

static void drawLabel(const char* str, int x, int y, uint16_t col, uint16_t sh, textdatum_t d) {
  canvas.setTextDatum(d);
  canvas.setTextColor(sh);
  canvas.drawString(str, x + 2, y + 2);
  canvas.setTextColor(col);
  canvas.drawString(str, x, y);
}

static uint16_t C_BLUE()  { return M5.Display.color565(37, 133, 196); }
static uint16_t C_CORAL() { return M5.Display.color565(238, 99, 82); }

// ================= 文字まわりの部品 =================
static int utf8Len(const String& s) {
  int c = 0;
  for (int i = 0; i < (int)s.length(); i++) if (((uint8_t)s[i] & 0xC0) != 0x80) c++;
  return c;
}

static String utf8Cut(const String& s, int maxChars) {
  int i = 0, c = 0, n = s.length();
  while (i < n && c < maxChars) {
    uint8_t b = s[i];
    i += (b < 0x80) ? 1 : (b < 0xE0) ? 2 : (b < 0xF0) ? 3 : 4;
    c++;
  }
  if (i > n) i = n;
  String r = s.substring(0, i);
  if (i < n) r += "...";
  return r;
}

// 画面の幅でおりかえして、まん中ぞろえで書く。次に書ける y を返す
static int drawWrapped(const String& s, int y, int maxW, int lineH) {
  String line;
  int i = 0, n = s.length();
  while (i < n) {
    uint8_t b = s[i];
    int len = (b < 0x80) ? 1 : (b < 0xE0) ? 2 : (b < 0xF0) ? 3 : 4;
    String ch = s.substring(i, i + len);
    if (line.length() > 0 && canvas.textWidth(line + ch) > maxW) {
      drawLabel(line.c_str(), (320 - canvas.textWidth(line)) / 2, y, TEXT_COL, TEXT_SH, top_left);
      y += lineH;
      line = "";
    }
    line += ch;
    i += len;
  }
  if (line.length() > 0) {
    drawLabel(line.c_str(), (320 - canvas.textWidth(line)) / 2, y, TEXT_COL, TEXT_SH, top_left);
    y += lineH;
  }
  return y;
}

static void chip(const char* t, uint16_t bg, uint16_t fg, int x, int y) {
  canvas.setFont(&fonts::lgfxJapanGothic_16);
  canvas.setTextDatum(top_left);
  int w = canvas.textWidth(t) + 18;
  canvas.fillRoundRect(x, y, w, 24, 12, bg);
  canvas.setTextColor(fg);
  canvas.drawString(t, x + 9, y + 4);
}

// ================= キャラを描く（かたむき対応） =================
static float g_px, g_py, g_s, g_sx, g_sy, g_cos, g_sin, g_pivx, g_pivy;
static int   g_fc;

static void T(float ox, float oy, int& x, int& y) {
  float fx = g_px + (ox - 256) * g_s * g_sx * g_fc;
  float fy = g_py + (oy - 470) * g_s * g_sy;
  float dx = fx - g_pivx, dy = fy - g_pivy;
  x = (int)(g_pivx + dx * g_cos - dy * g_sin + 0.5f);
  y = (int)(g_pivy + dx * g_sin + dy * g_cos + 0.5f);
}

static void ellT(float ox, float oy, float rx, float ry, uint16_t col) {
  const int N = 24;
  int cx, cy, ax, ay, bx, by;
  T(ox, oy, cx, cy);
  T(ox + rx, oy, ax, ay);
  for (int i = 1; i <= N; i++) {
    float a = 2 * PI * i / N;
    T(ox + rx * cosf(a), oy + ry * sinf(a), bx, by);
    canvas.fillTriangle(cx, cy, ax, ay, bx, by, col);
    ax = bx; ay = by;
  }
}

static void triT(float x0, float y0, float x1, float y1, float x2, float y2, uint16_t col) {
  int ax, ay, bx, by, cx, cy;
  T(x0, y0, ax, ay); T(x1, y1, bx, by); T(x2, y2, cx, cy);
  canvas.fillTriangle(ax, ay, bx, by, cx, cy, col);
}

static void barT(float x0, float y0, float x1, float y1, int r, uint16_t col) {
  int ax, ay, bx, by;
  T(x0, y0, ax, ay); T(x1, y1, bx, by);
  int n = max(abs(bx - ax), abs(by - ay)) + 1;
  for (int i = 0; i <= n; i++)
    canvas.fillCircle(ax + (bx - ax) * i / n, ay + (by - ay) * i / n, r, col);
}

static void drawChar(float px, float py, float s, float sx, float sy, int fc, float tl,
                     int eyeMode, int outfitId) {
  g_px = px; g_py = py; g_s = s; g_sx = sx; g_sy = sy; g_fc = fc;
  g_cos = cosf(tl); g_sin = sinf(tl);
  g_pivx = px; g_pivy = py + 150.0f * s * sy;

  ellT(200, 350, 38, 45, TFT_BLACK);
  ellT(315, 345, 40, 45, TFT_BLACK);
  ellT(252, 482, 156, 125, TFT_BLACK);
  ellT(373, 602, 42, 34, TFT_BLACK);

  if (outfitId == 1) {
    triT(340, 325, 298, 296, 298, 354, RIBBON_COL);
    triT(340, 325, 382, 296, 382, 354, RIBBON_COL);
    ellT(340, 325, 11, 11, RIBBON_DK);
  } else if (outfitId == 2) {
    triT(252, 568, 204, 542, 204, 594, BOW_COL);
    triT(252, 568, 300, 542, 300, 594, BOW_COL);
    ellT(252, 568, 11, 13, BOW_DK);
  }

  if (eyeMode == 0) {
    ellT(176, 452, 19, 19, BG);
    ellT(290, 452, 19, 19, BG);
  } else if (eyeMode == 1) {
    ellT(176, 452, 19, 3.8f, BG);
    ellT(290, 452, 19, 3.8f, BG);
  } else {
    int dot = max(1, (int)(5.0f * g_s * g_sx));
    const float ex[2] = {176, 290};
    for (int e = 0; e < 2; e++) {
      for (int i = 0; i <= 12; i++) {
        float ang = PI + PI * i / 12.0f;
        int x, y;
        T(ex[e] + cosf(ang) * 20.0f, 458 + sinf(ang) * 16.0f, x, y);
        canvas.fillCircle(x, y, dot, BG);
      }
    }
    int th = max(1, (int)(4.0f * g_s));
    const float cxs[2] = {146, 322};
    for (int c = 0; c < 2; c++)
      for (int k = 0; k < 2; k++) {
        float bx0 = cxs[c] + (k == 0 ? -13 : 11);
        barT(bx0 - 6, 512, bx0 + 6, 490, th, BLUSH_COL);
      }
  }
}

// ================= 動きを始める =================
static void startAction(uint32_t now) {
  bool big = (curScale > 0.45f);
  int r = random(100);
  endScale = curScale;
  if (big && r < 45)       endScale = SCALE_SMALL;
  else if (!big && r < 50) endScale = SCALE_BIG;

  float halfW = 160 * max(curScale, endScale);
  float minX = halfW + 6, maxX = 320 - halfW - 6;

  if (random(100) < 15) dirMove = -dirMove;
  float dx = dirMove * (float)random(40, 71);
  if (curX + dx > maxX || curX + dx < minX) {
    dirMove = -dirMove;
    dx = -dx;
  }

  startX = curX;
  endX = constrain(curX + dx, minX, maxX);
  startScale = curScale;
  face = (endX >= startX) ? 1 : -1;
  hops = 2 + random(3);
  actStart = now;
  actDur = hops * HOP_MS;
  acting = true;
  nextAt = now + ACTION_INTERVAL;
}

static void freezeChar() {
  curX = dispX;
  curScale = dispS;
  acting = false;
  returning = false;
  touchUntil = 0;
}

// ================= Macとの通信 =================
static String macUrl(const char* path) {
  return String("http://") + MAC_HOST + ":" + MAC_PORT + path;
}

// Macのサーバーが生きているか確かめる(右上の点の色に使う)
static bool pingMac() {
  if (WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http;
  http.setConnectTimeout(700);
  http.setTimeout(700);
  http.begin(macUrl("/ping"));
  int code = http.GET();
  http.end();
  return code == 200;
}

// 録音した音をMacに送って、返事をもらう（別タスク）
// 返事の形: 1行目=種類(0なし 1雑談 2相談 3あぶない) 2行目=聞こえた言葉 3行目=ひとこと
static void sendTask(void*) {
  HTTPClient http;
  http.setConnectTimeout(3000);
  http.setTimeout(90000);                 // 音声認識＋AIで時間がかかるので長め
  http.begin(macUrl("/audio"));
  http.addHeader("Content-Type", "application/octet-stream");
  http.addHeader("X-Sample-Rate", String(SAMPLE_RATE));
  int code = http.POST((uint8_t*)recBuf, sendBytes);
  bool ok = false;
  if (code == 200) {
    String body = http.getString();
    int a = body.indexOf('\n');
    int b = (a >= 0) ? body.indexOf('\n', a + 1) : -1;
    if (a >= 0 && b >= 0) {
      resKind  = body.substring(0, a).toInt();
      resHeard = body.substring(a + 1, b);
      resShort = body.substring(b + 1);
      resShort.trim();
      ok = true;
    }
  }
  http.end();
  sendState = ok ? 2 : 3;
  vTaskDelete(NULL);
}

// ================= お悩み相談の流れ =================
static void showReply(int k, const String& heard, const String& rep, uint32_t now) {
  askState = A_REPLY;
  kind = k;
  heardText = (k == K_DANGER) ? String("") : heard;     // あぶない言葉は画面に出さない
  replyText = rep;
  replyUntil = now + (k == K_DANGER ? SHOW_DANGER_MS : (rep.length() ? SHOW_AI_MS : SHOW_MS));
  if (k == K_CHAT) touchUntil = replyUntil;              // 雑談はうれしくて ハート＋にっこり
}

static String curReply() {
  if (kind == K_DANGER) return String(MSG_DANGER);
  if (replyText.length() > 0) return replyText;
  return String(kind == K_CONSULT ? MSG_CONSULT : MSG_CHAT);
}

static void abortRec() {
  if (askState == A_REC) {
    M5.Mic.end();
    askState = A_IDLE;
  }
}

static void startRecording(uint32_t now) {
  if (!wifiOK || recBuf == nullptr || sendState == 1) {      // Wi-Fiなしのときは見本の反応を順番に出す
    int k = 1 + (demoIdx++ % 3);
    showReply(k, k == K_CONSULT ? "相談があって" : "こんにちは", "", now);
    return;
  }
  askState = A_REC;
  recIdx = 0;
  recTotal = MAX_CHUNKS;
  recStart = now;
  levelNow = 0;
  missUntil = 0;
  errUntil = 0;
  M5.Mic.begin();
}

static void finishRecording(uint32_t now) {
  M5.Mic.end();
  size_t n = (size_t)recIdx * CHUNK;
  int peak = 0;
  for (size_t i = 0; i < n; i++) {
    int v = abs((int)recBuf[i]);
    if (v > peak) peak = v;
  }
  if (peak < MIN_PEAK) {                                     // ほぼ無音
    askState = A_IDLE;
    missUntil = now + 2500;
    return;
  }
  sendBytes = n * sizeof(int16_t);
  sendState = 1;
  askState = A_THINK;
  xTaskCreatePinnedToCore(sendTask, "send", 12288, nullptr, 1, nullptr, 0);
}

static void recordStep(uint32_t now, bool tapped) {
  if (recIdx < recTotal) {
    if (M5.Mic.record(recBuf + (size_t)recIdx * CHUNK, CHUNK, SAMPLE_RATE)) {
      int done = recIdx - 2;                                 // 2つ前のかたまりは録音が終わっている
      if (done >= 0) {
        int peak = 0;
        const int16_t* p = recBuf + (size_t)done * CHUNK;
        for (int i = 0; i < CHUNK; i++) { int v = abs((int)p[i]); if (v > peak) peak = v; }
        levelNow = peak;
      }
      recIdx++;
    }
    if (tapped && now - recStart > REC_MIN_MS) recTotal = recIdx;   // タップで録音おわり
  } else if (M5.Mic.isRecording() == 0) {
    finishRecording(now);
  }
}

// ================= はてな・点々 =================
static void drawQuestions(uint32_t now, float px, float py) {
  canvas.setFont(&fonts::lgfxJapanGothic_24);
  for (int i = 0; i < 3; i++) {
    float ph = now * 0.004f + i * 2.1f;
    float x = px + 84 + i * 26;
    float y = py - 60 - ((i == 1) ? 24 : 0) + 5.0f * sinf(ph);
    x = constrain(x, 14.0f, 306.0f);
    canvas.setTextSize(1.0f + 0.2f * i + 0.1f * sinf(ph));
    drawLabel("?", (int)x, (int)y, TFT_WHITE, TEXT_SH, middle_center);
  }
  canvas.setTextSize(1.0f);
}

static void drawDots(uint32_t now, float px, float py) {
  int k = (now / 250) % 3;
  for (int i = 0; i < 3; i++) {
    canvas.fillCircle((int)px + 90 + i * 20, (int)py - 50, (i == k) ? 7 : 4, TFT_WHITE);
  }
}

static void drawAskUI(uint32_t now, float px, float py) {
  // つながっているか(右上の点): 青=Macのサーバーとつながっている 赤=つながっていない
  canvas.fillCircle(308, 12, 5, (wifiOK && macOK) ? C_BLUE() : C_CORAL());

  if (askState == A_IDLE) {
    canvas.setFont(&fonts::lgfxJapanGothic_24);
    if (now < errUntil)       drawLabel("Macにつながらなかったよ", 160, 6, TEXT_COL, TEXT_SH, top_center);
    else if (now < missUntil) drawLabel("うまく聞こえなかったよ", 160, 6, TEXT_COL, TEXT_SH, top_center);
    else                      drawLabel("何か困りごと？", 160, 6, TEXT_COL, TEXT_SH, top_center);
    drawQuestions(now, px, py);
    canvas.fillRoundRect(BTN_X, BTN_Y, BTN_W, BTN_H, 23, TALK_COL);
    canvas.setFont(&fonts::lgfxJapanGothic_24);
    canvas.setTextDatum(middle_center);
    canvas.setTextColor(TFT_WHITE);
    canvas.drawString("話す", BTN_X + BTN_W / 2, BTN_Y + BTN_H / 2);
    if (!wifiOK) {
      canvas.setFont(&fonts::lgfxJapanGothic_16);
      drawLabel("Wi-Fiなし: 見本の反応を出すよ", 160, 36, TEXT_COL, TEXT_SH, top_center);
    }
  } else if (askState == A_REC) {
    canvas.setFont(&fonts::lgfxJapanGothic_24);
    drawLabel("きいてるよ…", 160, 6, TEXT_COL, TEXT_SH, top_center);
    drawDots(now, px, py);
    int w = constrain(levelNow * 196 / 6000, 0, 196);                      // 音の大きさ
    canvas.drawRoundRect(60, 192, 200, 12, 6, TFT_WHITE);
    if (w > 0) canvas.fillRect(62, 194, w, 8, TALK_COL);
    int left = max(0, ((int)(recTotal * 100) - (int)(now - recStart) + 999) / 1000);
    char buf[64];
    snprintf(buf, sizeof(buf), "あと%d秒  タップで送るよ", left);
    canvas.setFont(&fonts::lgfxJapanGothic_16);
    drawLabel(buf, 160, 212, TEXT_COL, TEXT_SH, top_center);
  } else if (askState == A_THINK) {
    canvas.setFont(&fonts::lgfxJapanGothic_24);
    drawLabel("かんがえてるよ…", 160, 6, TEXT_COL, TEXT_SH, top_center);
    drawDots(now, px, py);
    canvas.setFont(&fonts::lgfxJapanGothic_16);
    drawLabel("Macにそうだんちゅう", 160, 200, TEXT_COL, TEXT_SH, top_center);
  } else {                                                                   // 返事
    if (kind == K_DANGER) {
      chip("ご案内", C_CORAL(), TFT_WHITE, 8, 6);
      canvas.setFont(&fonts::lgfxJapanGothic_24);
      int y = drawWrapped(MSG_DANGER, 114, 296, 25);
      canvas.setFont(&fonts::lgfxJapanGothic_16);
      drawWrapped(MSG_HOTLINE, y + 3, 300, 19);
    } else {
      if (kind == K_CHAT) chip("雑談", M5.Display.color565(214, 220, 130), M5.Display.color565(38, 40, 12), 8, 6);
      else                chip("相談", M5.Display.color565(248, 200, 220), M5.Display.color565(42, 26, 34), 8, 6);
      if (heardText.length() > 0) {
        canvas.setFont(&fonts::lgfxJapanGothic_16);
        String h = "きこえた:「" + utf8Cut(heardText, 14) + "」";
        drawLabel(h.c_str(), 160, 130, TEXT_COL, TEXT_SH, top_center);
      }
      String rep = curReply();
      if (utf8Len(rep) <= 33) {
        canvas.setFont(&fonts::lgfxJapanGothic_24);
        drawWrapped(rep, 154, 296, 26);
      } else {
        canvas.setFont(&fonts::lgfxJapanGothic_16);
        drawWrapped(rep, 154, 300, 20);
      }
    }
  }
}

// ================= 着せ替え画面 =================
static void drawDress(uint32_t now) {
  canvas.fillScreen(BG);
  canvas.setFont(&fonts::lgfxJapanGothic_24);
  drawLabel("きせかえ", 160, 6, TEXT_COL, TEXT_SH, top_center);

  float sy = 1.0f + 0.02f * sinf(now * 0.004f);
  float sx = 1.0f - 0.01f * sinf(now * 0.004f);
  float s  = 0.40f;
  float py = 205 - 166.0f * s * sy;
  canvas.fillEllipse(76, 208, 46, 6, SHADOW);
  drawChar(76, py, s, sx, sy, 1, 0, ((now % BLINK_NORMAL) < 140) ? 1 : 0, outfit);

  const char* names[3] = {"なにもなし", "右耳のリボン", "蝶ネクタイ"};
  for (int i = 0; i < 3; i++) {
    int y = 40 + 60 * i;
    bool sel = (outfit == i);
    canvas.fillRoundRect(150, y, 164, 52, 10, sel ? BTN_SEL : BTN_COL);
    canvas.drawRoundRect(150, y, 164, 52, 10, TFT_WHITE);
    canvas.setTextDatum(middle_center);
    canvas.setTextColor(sel ? TFT_BLACK : TFT_WHITE);
    canvas.drawString(names[i], 232, y + 26);
  }
  canvas.setFont(&fonts::lgfxJapanGothic_16);
  drawLabel("まんなかボタンで もどる", 160, 218, TEXT_COL, TEXT_SH, top_center);
  canvas.pushSprite(0, 0);
}

// ================= setup / loop =================
static void bootText(const char* a, const char* b) {
  canvas.fillScreen(BG);
  canvas.setFont(&fonts::lgfxJapanGothic_24);
  drawLabel(a, 160, 100, TEXT_COL, TEXT_SH, middle_center);
  canvas.setFont(&fonts::lgfxJapanGothic_16);
  drawLabel(b, 160, 140, TEXT_COL, TEXT_SH, middle_center);
  canvas.pushSprite(0, 0);
}

void setup() {
  auto cfg = M5.config();
  cfg.internal_spk = false;          // マイクとスピーカーは同時に使えないので、スピーカーは使わない
  M5.begin(cfg);
  M5.Display.setBrightness(BRIGHTNESS);
  randomSeed(esp_random());

  canvas.setPsram(true);
  canvas.setColorDepth(16);
  canvas.createSprite(320, 240);

  BG         = M5.Display.color565(BG_R, BG_G, BG_B);
  SHADOW     = M5.Display.color565(BG_R * 85 / 100, BG_G * 88 / 100, BG_B * 90 / 100);
  HEART_COL  = M5.Display.color565(255, 95, 140);
  BLUSH_COL  = M5.Display.color565(255, 125, 165);
  TEXT_COL   = M5.Display.color565(255, 255, 255);
  TEXT_SH    = M5.Display.color565(60, 85, 105);
  BTN_COL    = M5.Display.color565(95, 135, 158);
  BTN_SEL    = M5.Display.color565(255, 210, 125);
  RIBBON_COL = M5.Display.color565(245, 95, 135);
  RIBBON_DK  = M5.Display.color565(200, 50, 95);
  BOW_COL    = M5.Display.color565(225, 65, 75);
  BOW_DK     = M5.Display.color565(160, 30, 45);
  TALK_COL   = M5.Display.color565(238, 99, 82);

  for (int i = 0; i < NUM_HEARTS; i++) hearts[i].active = false;

  // マイクの設定と、録音用のメモリ(PSRAM)
  auto mc = M5.Mic.config();
  mc.sample_rate    = SAMPLE_RATE;
  mc.magnification  = MIC_GAIN;
  M5.Mic.config(mc);
  recBuf = (int16_t*)ps_malloc((size_t)MAX_CHUNKS * CHUNK * sizeof(int16_t));

  bootText("おせっかいさん", "Wi-Fiにつなぐよ...");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 12000) delay(200);
  wifiOK = (WiFi.status() == WL_CONNECTED);

  if (wifiOK) {
    WiFi.setAutoReconnect(true);
    bootText("Macを探すよ...", (String(MAC_HOST) + ":" + MAC_PORT).c_str());
    macOK = pingMac();
    lastPing = millis();
    String ip = WiFi.localIP().toString();
    bootText(macOK ? "Macとつながったよ！" : "Macが見つからないよ",
             (String("M5: ") + ip + "  Mac: " + MAC_HOST).c_str());
    delay(3000);
  } else {
    bootText("Wi-Fiにつながらないよ", "見本の反応だけ出せるよ");
    delay(2500);
  }
  if (recBuf == nullptr) {
    bootText("メモリが足りないよ", "PSRAMをオンにしてね");
    delay(2500);
  }
  nextAt = millis() + FIRST_ACTION;
}

void loop() {
  M5.update();
  uint32_t now = millis();

  // 本体の下にある3つのボタン（左・まんなか・右）
  if (M5.BtnA.wasPressed()) { abortRec(); freezeChar(); mode = MODE_ASK; askState = (sendState == 1) ? A_THINK : A_IDLE; kind = K_NONE; }
  if (M5.BtnB.wasPressed()) { abortRec(); freezeChar(); mode = MODE_WANDER; returning = true; nextAt = now + 1500; }
  if (M5.BtnC.wasPressed()) { abortRec(); freezeChar(); mode = MODE_DRESS; }

  auto t = M5.Touch.getDetail();

  // ---- Macからの返事が届いたとき ----
  if (sendState >= 2) {
    if (mode == MODE_ASK && askState == A_THINK) {
      if (sendState == 2) {
        macOK = true;
        if (resKind == K_NONE) { askState = A_IDLE; missUntil = now + 2500; }   // 何も聞き取れなかった
        else                   showReply(resKind, resHeard, resShort, now);
      } else {
        macOK = false;
        askState = A_IDLE;
        errUntil = now + 3500;
      }
    }
    sendState = 0;
  }

  // ---- 着せ替え画面 ----
  if (mode == MODE_DRESS) {
    if (t.wasPressed() && t.y < 240 && t.x >= 150 && t.x <= 314) {
      for (int i = 0; i < 3; i++) {
        int y = 40 + 60 * i;
        if (t.y >= y && t.y <= y + 52) outfit = i;
      }
    }
    drawDress(now);
    delay(10);
    return;
  }

  // ---- お悩み相談の進行 ----
  if (mode == MODE_ASK) {
    if (askState == A_REPLY && now > replyUntil) { askState = A_IDLE; kind = K_NONE; touchUntil = 0; replyText = ""; }
    if (askState == A_REC) recordStep(now, t.wasPressed());
    if (askState == A_IDLE && wifiOK && now - lastPing > PING_EVERY) { lastPing = now; macOK = pingMac(); }
  }

  // ---- 画面をさわる ----
  bool busy = (mode == MODE_ASK && (askState == A_REC || askState == A_THINK));
  bool onTalkBtn = (mode == MODE_ASK && askState == A_IDLE && t.isPressed() &&
                    t.x >= BTN_X && t.x <= BTN_X + BTN_W && t.y >= BTN_Y && t.y <= BTN_Y + BTN_H);
  if (onTalkBtn && t.wasPressed()) startRecording(now);
  else if (!onTalkBtn && !busy && t.isPressed() && t.y < 240) touchUntil = now + TOUCH_HOLD_MS;
  bool reacting = (now < touchUntil);
  if (mode == MODE_ASK && askState == A_REPLY && kind == K_DANGER) reacting = false;   // あぶないときはハートなし

  // ---- 大きさ・位置・かたむきの目標 ----
  float tiltTarget = 0, tgtG = GROUND;
  if (mode == MODE_ASK) {
    float tgtS = 0.42f;
    tgtG = 176;
    tiltTarget = 0.30f + 0.05f * sinf(now * 0.003f);              // 首をかしげる
    if (askState == A_REC)   tiltTarget = 0.18f;
    if (askState == A_THINK) tiltTarget = 0.10f + 0.06f * sinf(now * 0.004f);
    if (askState == A_REPLY) {
      tgtS = (kind == K_DANGER) ? 0.30f : 0.36f;
      tgtG = (kind == K_DANGER) ? 108 : 124;
      tiltTarget = (kind == K_CONSULT) ? 0.30f + 0.05f * sinf(now * 0.003f) : 0.0f;
    }
    curX     += (160 - curX) * 0.08f;
    curScale += (tgtS - curScale) * 0.10f;
  } else {
    if (returning) {
      curScale += (SCALE_BIG - curScale) * 0.10f;
      if (fabsf(curScale - SCALE_BIG) < 0.01f) { curScale = SCALE_BIG; returning = false; }
    } else if (!acting && now >= nextAt) {
      startAction(now);
    }
  }
  tilt += (tiltTarget - tilt) * 0.12f;
  groundY += (tgtG - groundY) * 0.12f;

  float px = curX, s = curScale, hop = 0, sx = 1, sy = 1;

  if (acting) {
    float p = (now - actStart) / (float)actDur;
    if (p >= 1.0f) {
      acting = false;
      curX = endX;
      curScale = endScale;
      px = curX; s = curScale;
    } else {
      float hp = p * hops;
      int   idx = (int)hp;
      float u = hp - idx;
      px = startX + (endX - startX) * ((idx + u) / hops);
      s  = startScale + (endScale - startScale) * smooth(p);
      hop = 55.0f * s * 4.0f * u * (1.0f - u);
      float air = sinf(PI * u);
      float sq = (u < 0.15f) ? (0.15f - u) / 0.15f : (u > 0.85f ? (u - 0.85f) / 0.15f : 0.0f);
      sy = 1.0f + 0.08f * air - 0.15f * sq;
      sx = 1.0f - 0.05f * air + 0.15f * sq;
    }
  }
  if (!acting) {
    float rate = reacting ? 0.016f : 0.004f;
    float amp  = reacting ? 0.035f : 0.02f;
    sy = 1.0f + amp * sinf(now * rate);
    sx = 1.0f - 0.5f * amp * sinf(now * rate);
  }

  float py = groundY - 166.0f * s * sy - hop;
  dispX = px;
  dispS = s;

  if (reacting && now - lastSpawn > 170) {
    spawnHeart(px + random(-30, 31), py - 150.0f * s * sy, now);
    lastSpawn = now;
  }

  uint32_t blinkEvery = (mode == MODE_ASK && kind != K_DANGER) ? BLINK_ASK : BLINK_NORMAL;
  bool blink = (now % blinkEvery) < 140;
  int eyeMode = reacting ? 2 : (blink ? 1 : 0);

  canvas.fillScreen(BG);
  float sh = 1.0f - 0.4f * min(1.0f, hop / (55.0f * s));
  canvas.fillEllipse((int)px, (int)groundY + 3, max(2, (int)(115 * s * sh)), max(1, (int)(9 * s * sh + 2)), SHADOW);
  drawChar(px, py, s, sx, sy, face, tilt, eyeMode, outfit);
  drawHearts(now);

  if (mode == MODE_ASK) drawAskUI(now, px, py);
  canvas.pushSprite(0, 0);

  delay(10);
}
