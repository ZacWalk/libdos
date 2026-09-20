char text[2];
int main(void) {
  unsigned env; unsigned at; int length;
  env = 0;
  __far_copy(__seg(), (unsigned)&env, __psp(), 0x2c, 2);
  at = 0; length = 0;
  for (;;) {
    __far_copy(__seg(), (unsigned)text, env, at, 1);
    at = at + 1;
    if (text[0] != 0) { __int21(0x4000, 1, 1, (int)text); length = length + 1; }
    else if (length == 0) return 7;
    else { text[0] = 13; text[1] = 10; __int21(0x4000, 1, 2, (int)text); length = 0; }
  }
  return 7;
}
