// sounds.sc: a sound file played in the background. Touch the screen or
// press s: chime.wav (next to the script) plays while the ball goes on.
// Press m: the music starts or stops. The board has one audio output: while
// the music plays, playSound() returns -1 (the synthesizer has the output),
// so stop the music first. q or Ctrl+C stops it.

char *tune = "t132 l8 o4 v90 c e g > c < g e c e f a > c < a f a g b > d < b g b > c4 r4";

int main()
{
   enableGraphicMode();
   int x = width / 2;
   int y = height / 2;
   int dx = 3;
   int dy = 2;
   int r = height / 16;
   int wasTouched = 0;
   int message = 0;   // 1: played, 2: refused
   while (true)
   {
      int k = readKey();
      if (k == 'q')
         break;
      int now = touched();
      if (k == 's' || (now == 1 && wasTouched == 0))
      {
         if (playSound("chime.wav", 80) == 0)
            message = 1;
         else
            message = 2;
      }
      wasTouched = now;
      if (k == 'm')
      {
         if (musicPlaying() == 1)
            stopMusic();
         else
         {
            stopSound();
            playMusic(tune, 1);
         }
      }

      x = x + dx;
      y = y + dy;
      if (x < r || x > width - r)
         dx = -dx;
      if (y < r || y > height - r)
         dy = -dy;
      clear();
      uint16_t c = color565(80, 160, 255);
      if (soundPlaying() == 1)
         c = color565(255, 200, 60);
      for (int j = -r; j <= r; j++)
         for (int i = -r; i <= r; i++)
            if (i * i + j * j <= r * r && x + i >= 0 && x + i < width && y + j >= 0 && y + j < height)
               display[(y + j) * stride + x + i] = c;
      textColor(255, 255, 255);
      drawText(8, 20, "touch or s: chime   m: music   q: quit");
      if (musicPlaying() == 1)
         drawText(8, 40, "music playing");
      if (message == 1)
         drawText(8, height - 12, "playSound: started");
      if (message == 2)
         drawText(8, height - 12, "playSound: refused (the music has the output)");
      updateDisplay();
      delay(16);
   }
   stopSound();
   stopMusic();
   return 0;
}
