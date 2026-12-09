// Text on the screen, in colour and in four sizes, over a coloured
// background. Any key (or Ctrl+C) ends it.
//
//   livescript run textcolors.sc     (from a display shell)
//
// drawText(x, y, text): y is the text's baseline. textColor(r, g, b) and
// textSize(n) apply to the texts drawn after them. The texts appear at the
// next updateDisplay().

int main()
{
   enableGraphicMode();
   printfln("screen: %d x %d", width, height);

   int frame = 0;
   while (readKey() == 0)
   {
      // a background that moves: a rainbow, a band of colour a row
      for (int y = 0; y < height; y++)
      {
         uint16_t c = hsv2(y + frame, 255, 150);
         for (int x = 0; x < width; x++)
         {
            display[y * stride + x] = c;
         }
      }

      textSize(1);
      textColor(255, 255, 255);
      drawText(10, 20, "size 1, white");

      textSize(2);
      textColor(255, 80, 80);
      drawText(10, 60, "size 2, red");

      textSize(3);
      textColor(80, 255, 120);
      drawText(10, 110, "size 3, green");

      textSize(4);
      textColor(255, 220, 0);
      drawText(10, 170, "size 4");

      // a number, in a colour that changes
      textSize(2);
      textColor(frame & 255, 200, 255 - (frame & 255));
      drawText(10, height - 20, "frame");
      drawNumber(110, height - 20, frame);

      updateDisplay();
      frame++;
   }
   return 0;
}
