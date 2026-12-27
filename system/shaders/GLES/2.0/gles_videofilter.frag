#version 100

precision mediump float;

uniform sampler2D img;
uniform float m_alpha;
#ifdef GL_FRAGMENT_PRECISION_HIGH
varying highp vec2 cord;
#else
varying vec2 cord;
#endif

void main()
{
  gl_FragColor = vec4(texture2D(img, cord).rgb, m_alpha);
}
