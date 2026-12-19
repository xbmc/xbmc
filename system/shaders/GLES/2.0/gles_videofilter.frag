#version 100

precision mediump float;

uniform sampler2D img;
uniform float m_alpha;
varying vec2 cord;

void main()
{
  gl_FragColor = vec4(texture2D(img, cord).rgb, m_alpha);
}