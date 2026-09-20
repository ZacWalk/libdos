int __int21(int ax, int bx, int cx, int dx);
extern int __cf;
typedef int (*step_t)(int);
int twice(int v) { return v + v; }
int thrice(int v) { return v * 3; }
step_t steps[2] = { twice, thrice };
void finish(int code) { __int21(0x4c00 + code, 0, 0, 0); }
int main(void) {
  char buffer[8]; int file; int got;
  file = __int21(0x3c00, 0, 0, (int)"ROUND.TXT");
  if (__cf) return 1;
  __int21(0x4000, file, 3, (int)"abc");
  __int21(0x3e00, file, 0, 0);
  file = __int21(0x3d00, 0, 0, (int)"ROUND.TXT");
  got = __int21(0x3f00, file, 8, (int)buffer);
  __int21(0x3e00, file, 0, 0);
  __int21(0x4100, 0, 0, (int)"ROUND.TXT");
  if (__cf) return 2;
  if (got != 3 || buffer[2] != 'c') return 3;
  __int21(0x3d00, 0, 0, (int)"ROUND.TXT");
  if (!__cf) return 4;
  finish(steps[0](steps[1](7)));
  return 5;
}
