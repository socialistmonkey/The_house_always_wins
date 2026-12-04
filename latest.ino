                                                        // Slot machine game for Arduino Uno R3
//
// Board layout (3 reels, each one is a column of 3 LEDs):
//
//            reel 1    reel 2    reel 3
//   top      red 10    red 7     red 4
//   middle   green 11  green 6   green 3
//   bottom   yellow 12 yellow 5  yellow 2
//
//   Blue LED on pin 9 = score.
//   Knob (potentiometer) middle pin = KNOB_PIN (analog pin).
//
// How it plays:
//   1. Turn the knob (this is the lever pull). Nothing shuffles while you turn.
//   2. When you finish turning, the reels start shuffling. The faster you
//      turned, the faster (and longer) they shuffle.
//   3. The reels slow down and stop one by one, left to right. Each reel
//      overshoots by one step, settles back, and blinks once as it locks in.
//      If the first two reels match, the last reel takes extra long to stop.
//   4. All three reels on the same color = WIN. Prizes: yellow +1, red +2,
//      green +3 points. The bigger the prize, the longer the win animation.
//      The blue LED fades brighter with your score.
//   5. Reach 5 points = JACKPOT animation, then the score resets.
//   6. A loss plays a losing animation. Your score is not changed.
//   7. Several losses in a row quietly raise your win chance (fairness boost).
//   8. Leave it alone for a while and the LEDs cycle through idle animations.

// ---------- pins ----------
const int KNOB_PIN  = A0;
const int SCORE_PIN = 9;    // blue LED (PWM pin)

const int NUM_REELS   = 3;
const int NUM_SYMBOLS = 3;  // 0 = red (top), 1 = green (middle), 2 = yellow (bottom)

const int reelPins[NUM_REELS][NUM_SYMBOLS] = {
  {10, 11, 12},   // reel 1: red, green, yellow
  {7, 6, 5},      // reel 2: red, green, yellow
  {4, 3, 2}       // reel 3: red, green, yellow
};

// the 8 outer LEDs in a circle (the center LED, pin 6, is left out)
const int RING_LEDS = 8;
const int ringPins[RING_LEDS] = {12, 5, 2, 3, 4, 7, 10, 11};

// ---------- game settings (tweak these) ----------
const int WIN_CHANCE_PERCENT = 30;                 // base chance a spin is rigged to win
const int FAIR_AFTER_LOSSES = 3;                   // fairness boost starts after this many losses in a row
const int FAIR_BOOST_PERCENT = 8;                  // extra win chance for each further loss
const int FAIR_MAX_PERCENT = 70;                   // the rigged win chance never goes above this

const int MAX_STREAK = 5;                          // score needed for the jackpot
const byte prizePoints[NUM_SYMBOLS] = {2, 3, 1};   // red, green, yellow
const byte scoreBrightness[MAX_STREAK + 1] = {0, 25, 65, 115, 175, 255};

const float START_SPEED = 3.0;                     // how fast you must turn to start a pull
const float MOVING_SPEED = 1.5;                    // below this the knob counts as "not moving"
const unsigned long STOP_IDLE_MS = 400;            // knob still for this long = you are finished turning
const unsigned long SAMPLE_MS = 20;                // how often the knob is measured

const long SPIN_MIN_MS = 2000;                     // shuffle time after a slow turn
const long SPIN_MAX_MS = 3000;                     // shuffle time after a fast turn
const unsigned long STOP_GAP_MS = 900;             // delay between each reel starting to stop
const unsigned long SUSPENSE_MS = 700;             // extra wait before the last reel when two match
const unsigned long BLINK_MS = 90;                 // lock-in blink length
const int BOUNCE_BACK_MS = 170;                    // how long a reel sits on the overshoot step
const unsigned long IDLE_AFTER_MS = 10000;         // idle animation starts after this long

// ---------- state ----------
enum State { WAITING, ROTATING, SPINNING, STOPPING };
State state = WAITING;

byte pos[NUM_REELS];                // which LED (0-2) is lit on each reel
byte target[NUM_REELS];             // where each reel will stop
bool stopped[NUM_REELS];
bool settled[NUM_REELS];            // lock-in blink finished
bool slowing[NUM_REELS];
bool bounced[NUM_REELS];            // reel is on its overshoot step
int stopAt[NUM_REELS];              // how slow a reel must get before it stops
unsigned long lastStep[NUM_REELS];
unsigned long stopTime[NUM_REELS];
unsigned long lockTime[NUM_REELS];
int slowInterval[NUM_REELS];

float speed = 0;                    // how fast the knob is being turned right now
float peakSpeed = 0;                // fastest turning during this pull
float spinSpeed = 0;                // speed that sets how fast the reels shuffle
int lastValue = 0;
unsigned long lastSample = 0;
unsigned long lastMoveTime = 0;
unsigned long lockUntil = 0;
unsigned long spinStart = 0;
long spinDuration = 0;

int score = 0;
int lossStreak = 0;                 // losses in a row (for the fairness boost)
int shownBrightness = 0;            // current brightness of the blue LED

bool idleActive = false;
int idlePattern = 0;
int idleStep = 0;
int idleLoops = 0;
unsigned long lastIdleStep = 0;
unsigned long lastActivity = 0;

// ---------- LED helpers ----------
void allReelLeds(int level) {
  for (int r = 0; r < NUM_REELS; r++)
    for (int s = 0; s < NUM_SYMBOLS; s++)
      digitalWrite(reelPins[r][s], level);
}

void showReel(int r) {
  for (int s = 0; s < NUM_SYMBOLS; s++) {
    digitalWrite(reelPins[r][s], s == pos[r] ? HIGH : LOW);   // HIGH = full brightness
  }
}

void restoreReels() {
  allReelLeds(LOW);
  for (int r = 0; r < NUM_REELS; r++) showReel(r);
}

void stepReel(int r) {
  pos[r] = (pos[r] + 1) % NUM_SYMBOLS;   // move the lit LED down one
  showReel(r);
}

// fade the blue LED smoothly to a new brightness
void setScoreLed(int brightness) {
  while (shownBrightness != brightness) {
    if (shownBrightness < brightness) shownBrightness = min(shownBrightness + 3, brightness);
    else shownBrightness = max(shownBrightness - 3, brightness);
    analogWrite(SCORE_PIN, shownBrightness);
    delay(4);
  }
}

void updateScoreLed() {
  setScoreLed(scoreBrightness[min(score, MAX_STREAK)]);
}

// ---------- knob ----------
// faster pull = shorter time between steps
int spinInterval() {
  int interval = map((long)(spinSpeed * 10), 30, 600, 220, 40);
  return constrain(interval, 40, 220);
}

// each reel runs slightly slower than the one before so they drift out of sync
unsigned long reelInterval(int r) {
  return (unsigned long)spinInterval() * (100 + r * 15) / 100;
}

void readKnob(unsigned long now) {
  if (now - lastSample < SAMPLE_MS) return;
  lastSample = now;

  int value = analogRead(KNOB_PIN);       // raw 0-1023 reading
  int delta = abs(value - lastValue);
  lastValue = value;

  speed = speed * 0.8 + delta * 0.2;      // smoothed turning speed
  if (speed > MOVING_SPEED) lastMoveTime = now;
}

// ---------- idle animations ----------
// 0 = chase around the circle, 1 = wave across the columns,
// 2 = pulse out from the center, 3 = rows sweep down and up
const int IDLE_PATTERNS = 4;
const int IDLE_LOOPS_PER_PATTERN = 3;
const unsigned long idlePeriod[IDLE_PATTERNS] = {110, 150, 220, 150};
const int idleFrameCount[IDLE_PATTERNS] = {RING_LEDS, 4, 4, 4};
const int sweepOrder[4] = {0, 1, 2, 1};   // 0-1-2-1: there and back

void runIdle(unsigned long now) {
  if (!idleActive) {
    idleActive = true;
    allReelLeds(LOW);
    lastIdleStep = 0;
    idlePattern = 0;
    idleStep = 0;
    idleLoops = 0;
  }
  if (now - lastIdleStep < idlePeriod[idlePattern]) return;
  lastIdleStep = now;

  allReelLeds(LOW);

  if (idlePattern == 0) {
    // two LEDs chasing around the circle
    digitalWrite(ringPins[idleStep % RING_LEDS], HIGH);
    digitalWrite(ringPins[(idleStep + 1) % RING_LEDS], HIGH);

  } else if (idlePattern == 1) {
    // a wave across the columns: left, middle, right, middle
    int col = sweepOrder[idleStep];
    for (int s = 0; s < NUM_SYMBOLS; s++) digitalWrite(reelPins[col][s], HIGH);

  } else if (idlePattern == 2) {
    // pulse out from the center: center, the plus shape, the corners, dark
    if (idleStep == 0) {
      digitalWrite(6, HIGH);
    } else if (idleStep == 1) {
      digitalWrite(5, HIGH); digitalWrite(7, HIGH);
      digitalWrite(11, HIGH); digitalWrite(3, HIGH);
    } else if (idleStep == 2) {
      digitalWrite(12, HIGH); digitalWrite(2, HIGH);
      digitalWrite(10, HIGH); digitalWrite(4, HIGH);
    }

  } else {
    // rows sweep: top, middle, bottom, middle
    int row = sweepOrder[idleStep];
    for (int r = 0; r < NUM_REELS; r++) digitalWrite(reelPins[r][row], HIGH);
  }

  idleStep++;
  if (idleStep >= idleFrameCount[idlePattern]) {
    idleStep = 0;
    idleLoops++;
    if (idleLoops >= IDLE_LOOPS_PER_PATTERN) {
      idleLoops = 0;
      idlePattern = (idlePattern + 1) % IDLE_PATTERNS;
    }
  }
}

void stopIdle() {
  idleActive = false;
  restoreReels();
}

// ---------- show animations ----------
void intro() {
  for (int i = 0; i < RING_LEDS; i++) {
    digitalWrite(ringPins[i], HIGH);
    delay(70);
    digitalWrite(ringPins[i], LOW);
  }
}

// win animation: the bigger the prize, the longer and bigger the show
void celebrate(byte points) {
  // 1. the three winning LEDs strobe fast
  for (int i = 0; i < 6; i++) {
    for (int r = 0; r < NUM_REELS; r++) digitalWrite(reelPins[r][pos[r]], LOW);
    delay(60);
    for (int r = 0; r < NUM_REELS; r++) digitalWrite(reelPins[r][pos[r]], HIGH);
    delay(60);
  }

  // 2. light rises up the board, bottom row to top row
  allReelLeds(LOW);
  for (int row = NUM_SYMBOLS - 1; row >= 0; row--) {
    for (int r = 0; r < NUM_REELS; r++) digitalWrite(reelPins[r][row], HIGH);
    delay(120);
  }

  // 3. a fast lap around the circle, one lap per prize point
  allReelLeds(LOW);
  for (int lap = 0; lap < points; lap++) {
    for (int i = 0; i < RING_LEDS; i++) {
      digitalWrite(ringPins[i], HIGH);
      delay(45);
      digitalWrite(ringPins[i], LOW);
    }
  }

  // 4. everything flashes together (with the blue LED at full), one flash more than the prize points
  for (int i = 0; i < points + 1; i++) {
    allReelLeds(HIGH);
    analogWrite(SCORE_PIN, 255);
    delay(150);
    allReelLeds(LOW);
    analogWrite(SCORE_PIN, shownBrightness);
    delay(150);
  }

  restoreReels();   // show the winning LEDs again
}

void loseAnimation() {
  // the final LEDs blink slowly twice
  for (int i = 0; i < 2; i++) {
    for (int r = 0; r < NUM_REELS; r++) digitalWrite(reelPins[r][pos[r]], LOW);
    delay(250);
    for (int r = 0; r < NUM_REELS; r++) digitalWrite(reelPins[r][pos[r]], HIGH);
    delay(250);
  }

  // then the rows fall away from top to bottom
  allReelLeds(LOW);
  for (int row = 0; row < NUM_SYMBOLS; row++) {
    for (int r = 0; r < NUM_REELS; r++) digitalWrite(reelPins[r][row], HIGH);
    delay(140);
    for (int r = 0; r < NUM_REELS; r++) digitalWrite(reelPins[r][row], LOW);
  }
  delay(200);

  restoreReels();
}

void jackpot() {
  setScoreLed(255);
  allReelLeds(LOW);

  // LEDs race around the circle
  for (int round = 0; round < 3; round++) {
    for (int i = 0; i < RING_LEDS; i++) {
      digitalWrite(ringPins[i], HIGH);
      delay(55);
      digitalWrite(ringPins[i], LOW);
    }
  }

  // everything flashes
  for (int i = 0; i < 5; i++) {
    allReelLeds(HIGH);
    delay(150);
    allReelLeds(LOW);
    delay(150);
  }

  score = 0;
  setScoreLed(0);
  restoreReels();
}

// ---------- game flow ----------
void startRotating(unsigned long now) {
  state = ROTATING;
  peakSpeed = speed;
  lastMoveTime = now;
  lastActivity = now;
}

void startSpinning(unsigned long now) {
  state = SPINNING;
  spinSpeed = peakSpeed;
  spinStart = now;
  spinDuration = constrain(map((long)(peakSpeed * 10), 30, 600, SPIN_MIN_MS, SPIN_MAX_MS),
                           SPIN_MIN_MS, SPIN_MAX_MS);
  for (int r = 0; r < NUM_REELS; r++) lastStep[r] = now;
}

void spinReels(unsigned long now) {
  for (int r = 0; r < NUM_REELS; r++) {
    if (now - lastStep[r] >= reelInterval(r)) {
      lastStep[r] = now;
      stepReel(r);
    }
  }
}

void beginStopping(unsigned long now) {
  // win chance goes up after several losses in a row
  int chance = WIN_CHANCE_PERCENT;
  if (lossStreak > FAIR_AFTER_LOSSES) {
    chance += (lossStreak - FAIR_AFTER_LOSSES) * FAIR_BOOST_PERCENT;
  }
  chance = min(chance, FAIR_MAX_PERCENT);

  // decide the result up front
  if (random(100) < chance) {
    // rigged win: yellow is common, red less, green (the biggest prize) rare
    int roll = random(100);
    byte color;
    if (roll < 10) color = 1;          // green
    else if (roll < 40) color = 0;     // red
    else color = 2;                    // yellow
    for (int r = 0; r < NUM_REELS; r++) target[r] = color;
  } else {
    for (int r = 0; r < NUM_REELS; r++) target[r] = random(NUM_SYMBOLS);
  }

  for (int r = 0; r < NUM_REELS; r++) {
    stopped[r] = false;
    settled[r] = false;
    slowing[r] = false;
    bounced[r] = false;
    stopAt[r] = 250;
    stopTime[r] = now + (unsigned long)r * STOP_GAP_MS;
  }

  // first two reels match: the last reel builds suspense
  if (target[0] == target[1]) {
    stopTime[2] += SUSPENSE_MS;
    stopAt[2] = 450;
  }

  state = STOPPING;
}

// returns true when every reel has stopped and finished its lock-in blink
bool slowReels(unsigned long now) {
  bool allDone = true;

  for (int r = 0; r < NUM_REELS; r++) {
    if (stopped[r]) {
      // lock-in blink: off for a moment, then back on
      if (!settled[r]) {
        if (now - lockTime[r] < BLINK_MS) {
          digitalWrite(reelPins[r][pos[r]], LOW);
        } else {
          digitalWrite(reelPins[r][pos[r]], HIGH);
          settled[r] = true;
        }
      }
      if (!settled[r]) allDone = false;
      continue;
    }
    allDone = false;

    if (now < stopTime[r]) {
      // not this reel's turn yet, keep shuffling
      if (now - lastStep[r] >= reelInterval(r)) {
        lastStep[r] = now;
        stepReel(r);
      }
      continue;
    }

    if (!slowing[r]) {
      slowing[r] = true;
      slowInterval[r] = max(80, (int)reelInterval(r));   // start slowing from current speed
    }

    if (now - lastStep[r] >= (unsigned long)slowInterval[r]) {
      lastStep[r] = now;

      if (bounced[r]) {
        // settle back from the overshoot onto the target and lock in
        pos[r] = target[r];
        showReel(r);
        stopped[r] = true;
        lockTime[r] = now;
        continue;
      }

      // slow enough AND sitting on its target: overshoot one step, then settle back
      if (pos[r] == target[r] && slowInterval[r] >= stopAt[r]) {
        stepReel(r);
        bounced[r] = true;
        slowInterval[r] = BOUNCE_BACK_MS;
        continue;
      }

      stepReel(r);
      slowInterval[r] = slowInterval[r] * 13 / 10;   // each step takes 30% longer
    }
  }
  return allDone;
}

void showResult() {
  bool win = (pos[0] == pos[1]) && (pos[1] == pos[2]);

  if (win) {
    lossStreak = 0;
    byte points = prizePoints[pos[0]];
    celebrate(points);
    score += points;
    updateScoreLed();   // blue LED fades up as the reward
    if (score >= MAX_STREAK) jackpot();
  } else {
    lossStreak++;
    loseAnimation();    // score stays the same
  }

  // ignore the knob for a moment so it doesn't instantly restart
  lastValue = analogRead(KNOB_PIN);
  speed = 0;
  lockUntil = millis() + 800;
  lastActivity = millis();
  state = WAITING;
}

// ---------- Arduino ----------
void setup() {
  for (int r = 0; r < NUM_REELS; r++) {
    for (int s = 0; s < NUM_SYMBOLS; s++) pinMode(reelPins[r][s], OUTPUT);
  }
  pinMode(SCORE_PIN, OUTPUT);

  randomSeed(analogRead(A5));            // unconnected pin = random noise

  for (int r = 0; r < NUM_REELS; r++) pos[r] = random(NUM_SYMBOLS);

  intro();
  restoreReels();

  lastValue = analogRead(KNOB_PIN);
  lastActivity = millis();
}

void loop() {
  unsigned long now = millis();
  readKnob(now);

  switch (state) {
    case WAITING:
      if (now >= lockUntil && speed > START_SPEED) {
        if (idleActive) stopIdle();
        startRotating(now);
      } else if (now - lastActivity > IDLE_AFTER_MS) {
        runIdle(now);
      }
      break;

    case ROTATING:
      // you are still turning: remember the fastest speed, wait for you to finish
      if (speed > peakSpeed) peakSpeed = speed;
      if (now - lastMoveTime > STOP_IDLE_MS) startSpinning(now);
      break;

    case SPINNING:
      spinReels(now);
      if (now - spinStart >= (unsigned long)spinDuration) beginStopping(now);
      break;

    case STOPPING:
      if (slowReels(now)) showResult();
      break;
  }
}