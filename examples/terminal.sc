// Writing on the terminal: printf() and printfln(), with numbers, floats
// and a small table. No screen, no keyboard: it runs from any shell.
//
//   livescript run terminal.sc

int main()
{
   printfln("Hello from LiveScript");

   // printf() keeps the line open, printfln() ends it
   printf("counting:");
   for (int i = 1; i <= 5; i++)
   {
      printf(" %d", i);
   }
   printfln("");

   // a table of squares and square roots
   printfln("  n   n*n   n/3");
   for (int n = 1; n <= 6; n++)
   {
      float third = n / 3.0;
      printfln("%3d %5d   %f", n, n * n, third);
   }

   // the time it takes
   uint32_t t0 = micros();
   int sum = 0;
   for (int i = 0; i < 10000; i++)
   {
      sum = sum + i;
   }
   printfln("sum of 0..9999 = %d in %d us", sum, micros() - t0);
   return 0;
}
