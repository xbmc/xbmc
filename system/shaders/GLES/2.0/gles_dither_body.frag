#if defined(XBMC_DITHER)
  if (m_ditherEnabled > 0.0)
  {
    vec2 ditherpos = gl_FragCoord.xy / m_dithersize;
#if __VERSION__ >= 300
    float ditherval = texture(m_dither, ditherpos).r * 16.0;
#else
    float ditherval = texture2D(m_dither, ditherpos).r * 16.0;
#endif
    rgb = floor(rgb * m_ditherquant + ditherval) / m_ditherquant;
  }
#endif
