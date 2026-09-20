int __int21(int ax, int bx, int cx, int dx);
void say(int ok) { __int21(0x0200, 0, 0, ok ? 'Y' : 'N'); }
int main(void) {
  long fraction = (long)(1.02 * 65536);
  __int21(0x0200, 0, 0, '[');
  say(sizeof(65535u) == 2); say(sizeof(40000u) == 2); say(sizeof(40000) == 4);
  say(((unsigned)0x8000 >> 15) == 1); say((unsigned char)0x1ff == 255); say((char)0x80 < 0);
  say(fraction == 66846L);
  __int21(0x0200, 0, 0, ']');
  return 0;
}
