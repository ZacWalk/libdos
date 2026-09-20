int seed = 10;
char big[50000];
static int bump(int v) { return v + 32; }
int (*fn)(int) = bump;
int main(void) {
  if ((unsigned)&seed == 0 || (unsigned)&bump == 0) return 1;
  if (big[0] != 0 || big[49999] != 0) return 2;
  if (__seg() == __psp()) return 3;
  big[49999] = (char)fn(seed);
  return big[49999];
}
