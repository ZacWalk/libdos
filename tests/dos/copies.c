int __int21(int ax, int bx, int cx, int dx);
struct pair { int a; long b; char tag[5]; };
struct pair first, second;
char zeroed[20000];
int main(void) {
  struct pair local;
  first.a = 7; first.b = 70000; first.tag[0] = 'p'; first.tag[4] = 'q';
  local = first; second = local; local.a = 1;
  zeroed[19999] = 5;
  __int21(0x0200, 0, 0, second.a == 7 && second.b == 70000 && second.tag[4] == 'q' &&
    local.a == 1 && first.a == 7 && zeroed[0] == 0 ? 'S' : 'N');
  return zeroed[19999];
}
