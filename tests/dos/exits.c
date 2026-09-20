int fib(int n) { if (n < 2) return n; return fib(n - 1) + fib(n - 2); }
int counter;
int scale(int v, int f) { return (v * f) >> 2; }
struct point { int x; int y; };
struct point grid[4];
int total(int *values, int count) {
  int sum; int i; sum = 0;
  for (i = 0; i < count; i = i + 1) sum = sum + values[i];
  return sum;
}
int length(char *s) { int n; n = 0; while (*s) { n = n + 1; s = s + 1; } return n; }
int main(void) {
  int i; int sum; int local[4]; char *text;
  sum = 0;
  for (i = 0; i < 10; i = i + 1) sum = sum + scale(i, 6);
  counter = 0;
  while (counter < 5) counter = counter + 1;
  switch (counter) { case 4: return 1; case 5: break; default: return 2; }
  for (i = 0; i < 4; i = i + 1) { local[i] = i * 2; grid[i].x = i; grid[i].y = i + 1; }
  sum = sum + total(local, 4);
  for (i = 0; i < 4; i = i + 1) sum = sum + grid[i].x * grid[i].y;
  text = "abcdef";
  sum = sum + length(text);
  return sum + fib(12) + counter;
}
