/* GVN folds the guard into a jump, which cuts the loop below off from the entry.  The loop keeps
   its back edge; once its header phi loses the entry operand, the decrement is defined through
   itself (left = left - 1), and GVN must not transform it as if it were reachable code (it used
   to rewrite the decrement with a growing constant forever). */
long f (long budget) {
  long ex = 0, left = budget;
  long t = 214;
  t &= 0xffffff;
  t += 53;
  if ((unsigned long) t >= 256) return ex;
  do left--;
  while (left > 0);
  ex = left + 1;
  return ex;
}

int main (void) { return (int) f (5); }
