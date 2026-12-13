#ifdef GL_FRAGMENT_PRECISION_HIGH
#define TM_PREC highp
#else
#define TM_PREC mediump
#endif

#if (defined(KODI_TONE_MAPPING_ACES) || defined(KODI_TONE_MAPPING_HABLE))
const TM_PREC float ST2084_m1 = 2610.0 / (4096.0 * 4.0);
const TM_PREC float ST2084_m2 = (2523.0 / 4096.0) * 128.0;
const TM_PREC float ST2084_c1 = 3424.0 / 4096.0;
const TM_PREC float ST2084_c2 = (2413.0 / 4096.0) * 32.0;
const TM_PREC float ST2084_c3 = (2392.0 / 4096.0) * 32.0;
#endif

#if defined(KODI_TONE_MAPPING_REINHARD)
TM_PREC float reinhard(TM_PREC float x)
{
  return x * (1.0 + x / (m_toneP1 * m_toneP1)) / (1.0 + x);
}
#endif

#if defined(KODI_TONE_MAPPING_ACES)
TM_PREC vec3 aces(TM_PREC vec3 x)
{
  TM_PREC float A = 2.51;
  TM_PREC float B = 0.03;
  TM_PREC float C = 2.43;
  TM_PREC float D = 0.59;
  TM_PREC float E = 0.14;
  return (x * (A * x + B)) / (x * (C * x + D) + E);
}
#endif

#if defined(KODI_TONE_MAPPING_HABLE)
TM_PREC vec3 hable(TM_PREC vec3 x)
{
  TM_PREC float A = 0.15;
  TM_PREC float B = 0.5;
  TM_PREC float C = 0.1;
  TM_PREC float D = 0.2;
  TM_PREC float E = 0.02;
  TM_PREC float F = 0.3;
  return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - E / F;
}
#endif

#if (defined(KODI_TONE_MAPPING_ACES) || defined(KODI_TONE_MAPPING_HABLE))
TM_PREC vec3 inversePQ(TM_PREC vec3 x)
{
  x = pow(max(x, 0.0), vec3(1.0 / ST2084_m2));
  x = max(x - ST2084_c1, 0.0) / (ST2084_c2 - ST2084_c3 * x);
  x = pow(x, vec3(1.0 / ST2084_m1));
  return x;
}
#endif

