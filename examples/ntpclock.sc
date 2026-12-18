// ntpclock.sc: a clock set from the internet. It asks a time server (NTP,
// over UDP) for the time, then keeps it with millis() and asks again every
// 15 minutes. A dial with three hands, the time and the date.
//
// Turn Wi-Fi on first (wifi on). The argument is the time zone, in hours
// from UTC: livescript run ntpclock.sc 1 for Paris in winter, -5 for New
// York, 5.5 for India. Any key or Ctrl+C stops it.

#define RESYNC_MS 900000    // 15 minutes
// 1900 to 1970 is 2208988800 s: adding 2^32 - 2208988800 is the same in
// 32-bit arithmetic, and stays within an int literal
#define NTP_TO_UNIX_ADD 2085978496

uint8_t packet[48];
char text[32];

int zone;                   // seconds from UTC
uint32_t unixAtSync;        // the time the server gave, in seconds since 1970
uint32_t millisAtSync;      // millis() when it came
int synced;                 // 1 once the server has answered
int lastSyncHour = -1;
int lastSyncMinute = -1;

// the dial
int cx;
int cy;
int radius;
// the text beside it (or under it on a tall screen): where, and how big.
// textSize(n) draws the 5x7 font n times: a character 6n wide, 7n high.
int textX;
int textY;
int timeSize;
int dateSize;
int footSize;

// the largest size at which n characters fit in w pixels, 1 to 8
int fit(int n, int w)
{
   int k = w / (6 * n);
   if (k < 1)
      k = 1;
   if (k > 8)
      k = 8;
   return k;
}

float cosOf(float a)
{
   return sin(a + 1.5707963);
}

// asks the server; 1 if it answered
int askTime()
{
   int u = netUdp(0);
   if (u < 0)
      return 0;
   for (int i = 0; i < 48; i++)
      packet[i] = 0;
   packet[0] = 0x1B;        // version 3, a client's request
   uint32_t sent = millis();
   netSendTo(u, "pool.ntp.org", 123, packet, 48);
   int n = netRecv(u, packet, 48, 3000);
   uint32_t came = millis();
   netClose(u);
   if (n < 48)
      return 0;
   // the time it left the server: seconds since 1900, big-endian, at 40
   uint32_t seconds = packet[40];
   seconds = seconds * 256 + packet[41];
   seconds = seconds * 256 + packet[42];
   seconds = seconds * 256 + packet[43];
   if (seconds == 0)
      return 0;
   unixAtSync = seconds + NTP_TO_UNIX_ADD;
   // half the round trip: the time the answer took to come
   millisAtSync = came - (came - sent) / 2;
   synced = 1;
   uint32_t local = unixAtSync + zone;
   lastSyncHour = (local / 3600) % 24;
   lastSyncMinute = (local / 60) % 60;
   return 1;
}

// two digits of n at text[at]
void twoDigits(int at, int n)
{
   text[at] = 48 + n / 10;     // '0' + the digit
   text[at + 1] = 48 + n % 10;
}

void box(int x0, int y0, int x1, int y1, uint16_t c)
{
   if (x0 < 0)
      x0 = 0;
   if (y0 < 0)
      y0 = 0;
   if (x1 > width)
      x1 = width;
   if (y1 > height)
      y1 = height;
   for (int y = y0; y < y1; y++)
      for (int x = x0; x < x1; x++)
         display[y * stride + x] = c;
}

// a line from the middle of the dial, at angle a (0 at twelve, clockwise),
// from r0 to r1 pixels out, t pixels thick
void hand(float a, int r0, int r1, int t, uint16_t c)
{
   float dx = sin(a);
   float dy = -cosOf(a);
   for (int r = r0; r <= r1; r++)
   {
      int x = cx + dx * r;
      int y = cy + dy * r;
      box(x - t / 2, y - t / 2, x - t / 2 + t, y - t / 2 + t, c);
   }
}

void drawDial(int h, int m, int s)
{
   uint16_t tick = color565(90, 90, 110);
   uint16_t hour = color565(230, 230, 240);
   int big = radius / 30 + 2;
   for (int i = 0; i < 60; i++)
   {
      float a = i * 6.2831853 / 60;
      if (i % 5 == 0)
         hand(a, radius - radius / 8, radius, big, hour);
      else
         hand(a, radius - radius / 20, radius, 2, tick);
   }
   float pi2 = 6.2831853;
   hand((h % 12 + m / 60.0) * pi2 / 12, 0, radius / 2, big + 2, color565(255, 255, 255));
   hand((m + s / 60.0) * pi2 / 60, 0, radius * 4 / 5, big, color565(200, 220, 255));
   hand(s * pi2 / 60, 0, radius * 9 / 10, 2, color565(255, 60, 40));
   box(cx - big, cy - big, cx + big, cy + big, color565(255, 60, 40));
}

// days since 1970 to year, month, day (H. Hinnant's civil_from_days)
int year;
int month;
int day;
void dateOf(int days)
{
   int z = days + 719468;
   int era = z / 146097;
   int doe = z - era * 146097;
   int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
   int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
   int mp = (5 * doy + 2) / 153;
   day = doy - (153 * mp + 2) / 5 + 1;
   month = mp + 3;
   if (month > 12)
      month = month - 12;
   year = yoe + era * 400;
   if (month <= 2)
      year++;
}

// the dial, the time and the date for t (seconds since 1970, local)
void showTime(uint32_t t)
{
   int s = t % 60;
   int m = (t / 60) % 60;
   int h = (t / 3600) % 24;
   dateOf(t / 86400);
   clear();
   drawDial(h, m, s);
   // the time, the date, when it last asked (y: each line's baseline)
   int y = textY + 7 * timeSize;
   twoDigits(0, h);
   text[2] = ':';
   twoDigits(3, m);
   text[5] = ':';
   twoDigits(6, s);
   text[8] = 0;
   textColor(255, 255, 255);
   textSize(timeSize);
   drawText(textX, y, text);
   y = y + 7 * dateSize + 3 * timeSize;
   twoDigits(0, year / 100);
   twoDigits(2, year % 100);
   text[4] = '-';
   twoDigits(5, month);
   text[7] = '-';
   twoDigits(8, day);
   text[10] = 0;
   textColor(200, 220, 255);
   textSize(dateSize);
   drawText(textX, y, text);
   y = y + 7 * footSize + 4 * dateSize;
   text[0] = 'N';
   text[1] = 'T';
   text[2] = 'P';
   text[3] = ' ';
   twoDigits(4, lastSyncHour);
   text[6] = ':';
   twoDigits(7, lastSyncMinute);
   text[9] = 0;
   textColor(120, 120, 140);
   textSize(footSize);
   drawText(textX, y, text);
   updateDisplay();
}

int main()
{
   if (netReady() == 0)
   {
      printfln("no network: wifi on, then try again");
      return 1;
   }
   zone = 0;
   if (argc > 0)
      zone = argf(0) * 3600;
   enableGraphicMode();
   // the dial on the left of a wide screen, on top of a tall one
   // the dial on the left of a wide screen, on top of a tall one; the
   // text in what is left, as big as fits
   int room;
   if (width >= height)
   {
      int side = height;
      if (side > width * 3 / 5)
         side = width * 3 / 5;
      radius = side * 9 / 20;
      cx = side / 2;
      cy = height / 2;
      textX = side + 8;
      room = width - textX - 4;
   }
   else
   {
      int side = width;
      if (side > height * 3 / 5)
         side = height * 3 / 5;
      radius = side * 9 / 20;
      cx = width / 2;
      cy = side / 2;
      textX = 8;
      room = width - 16;
   }
   timeSize = fit(8, room);     // 12:34:56
   dateSize = fit(10, room);    // 2026-12-18
   footSize = fit(9, room);     // NTP 12:34
   if (dateSize > timeSize)
      dateSize = timeSize;
   if (footSize > dateSize)
      footSize = dateSize;
   // the three lines, centred beside the dial or under it
   int block = 7 * timeSize + 3 * timeSize + 7 * dateSize + 4 * dateSize + 7 * footSize;
   if (width >= height)
      textY = (height - block) / 2;
   else
      textY = cy * 2 + (height - cy * 2 - block) / 2;
   if (askTime() == 0)
      printfln("pool.ntp.org did not answer: trying again");
   uint32_t lastAsk = millis();
   int shown = -1;
   while (readKey() == 0)
   {
      uint32_t now = millis();
      if ((synced == 0 && now - lastAsk > 5000) || now - lastAsk > RESYNC_MS)
      {
         askTime();
         lastAsk = millis();
      }
      if (synced == 0)
      {
         clear();
         textColor(255, 255, 255);
         textSize(2);
         drawText(16, height / 2, "Asking pool.ntp.org...");
         updateDisplay();
         delay(200);
      }
      else
      {
         uint32_t t = unixAtSync + (now - millisAtSync) / 1000 + zone;
         int s = t % 60;
         if (s == shown)
            delay(20);
         else
         {
            shown = s;
            showTime(t);
         }
      }
   }
   return 0;
}
