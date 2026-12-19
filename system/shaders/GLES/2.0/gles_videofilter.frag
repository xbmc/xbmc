#version 100

precision mediump float;

uniform sampler2D img;
#ifdef GL_FRAGMENT_PRECISION_HIGH
varying highp vec2 cord;
#else
varying vec2 cord;
#endif

void main()
{
  gl_FragColor = texture2D(img, cord);
}