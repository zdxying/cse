// Member calls read their receiver: c.getOmega() must not be reused across the
// impure touch(), which may change the object (CSE, LICM, LoopUnroll).
struct Cell {
  double omega;
  double getOmega() { return omega; }
};

Cell* g_cell = 0;

double touch() {
  g_cell->omega = 10.0;
  return 1.0;
}

//@cse
double sf_cse_receiver(Cell& c) {
  double a = c.getOmega();
  double z = touch();
  double b = c.getOmega();
  return a + b + z;
}

double ref_cse_receiver(Cell& c) {
  double a = c.getOmega();
  double z = touch();
  double b = c.getOmega();
  return a + b + z;
}

//@cse
double sf_licm_receiver(Cell& c, int n) {
  double s = 0.0;
  for (int i = 0; i < n; ++i) {
    s = s + c.getOmega();
    double z = touch();
    s = s + z;
  }
  return s;
}

double ref_licm_receiver(Cell& c, int n) {
  double s = 0.0;
  for (int i = 0; i < n; ++i) {
    s = s + c.getOmega();
    double z = touch();
    s = s + z;
  }
  return s;
}

//@cse
double sf_unroll_receiver(Cell& c) {
  double s = 0.0;
  for (int i = 0; i < 2; ++i) {
    double t = c.getOmega();
    double z = touch();
    s = s + t + z;
  }
  return s;
}

double ref_unroll_receiver(Cell& c) {
  double s = 0.0;
  for (int i = 0; i < 2; ++i) {
    double t = c.getOmega();
    double z = touch();
    s = s + t + z;
  }
  return s;
}

//@cse
double sf_plain_receiver(Cell& c) {
  double a = c.getOmega();
  double b = c.getOmega();
  return a + b;
}

double ref_plain_receiver(Cell& c) {
  double a = c.getOmega();
  double b = c.getOmega();
  return a + b;
}
