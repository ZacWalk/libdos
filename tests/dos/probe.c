int __int21(int ax, int bx, int cx, int dx);
extern int __cf;
int main(void) {
  int i;
  int found = 0;
  for (i = 0; i < 40; ++i) { __int21(0x4e00, 0, 0, (int)"*.TXT"); if (!__cf) ++found; }
  for (i = 0; i < 40; ++i) { __int21(0x4e00, 0, 0, (int)"ONE.TXT"); if (!__cf) ++found; }
  __int21(0x0200, 0, 0, found == 80 ? 'Y' : 'N');
  return 0;
}
