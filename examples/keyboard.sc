// The keyboard: the arrows (or Z Q S D) move a square, letters you type are
// written under it, Backspace rubs one out, Escape ends it.
//
//   livescript run keyboard.sc       (from a display shell, with a keyboard)
//
// keyHeld(c) is 1 while a key is down: smooth movement.
// readKey() gives each key press once (and its repeats): typing.
// Codes: 128 Up, 129 Down, 130 Left, 131 Right, 27 Escape, 10 Enter, 8 Backspace.

char typed[40];
int count = 0;

int main()
{
   enableGraphicMode();
   int x = width / 2;
   int y = height / 2;
   int size = 20;
   uint16_t back = color565(20, 20, 40);
   uint16_t square = color565(0, 200, 255);
   typed[0] = 0;
   printfln("arrows move, type letters, Escape ends");

   while (true)
   {
      // held keys: the square moves while they are down
      if (keyHeld(130) || keyHeld(113)) x = x - 3;
      if (keyHeld(131) || keyHeld(100)) x = x + 3;
      if (keyHeld(128) || keyHeld(122)) y = y - 3;
      if (keyHeld(129) || keyHeld(115)) y = y + 3;
      if (x < 0) x = 0;
      if (y < 30) y = 30;
      if (x > width - size) x = width - size;
      if (y > height - size - 40) y = height - size - 40;

      // pressed keys: one at a time
      int k = readKey();
      while (k != 0)
      {
         if (k == 27)
         {
            printfln("you typed: %s", typed);
            return 0;
         }
         if ((k == 8 || k == 127) && count > 0)
         {
            count--;
            typed[count] = 0;
         }
         if (k >= 32 && k < 127 && count < 39)
         {
            typed[count] = k;
            count++;
            typed[count] = 0;
            printfln("key %d '%c'", k, k);
         }
         k = readKey();
      }

      // the frame
      for (int i = 0; i < stride * height; i++)
      {
         display[i] = back;
      }
      for (int dy = 0; dy < size; dy++)
      {
         for (int dx = 0; dx < size; dx++)
         {
            display[(y + dy) * stride + x + dx] = square;
         }
      }
      textSize(1);
      textColor(200, 200, 200);
      drawText(4, 14, "arrows: move  letters: type  Esc: quit");
      textSize(2);
      if (count == 0)
      {
         textColor(120, 120, 120);
         drawText(4, height - 10, "type something...");
      }
      else
      {
         textColor(255, 255, 0);
         drawText(4, height - 10, typed);
      }
      updateDisplay();
   }
}
