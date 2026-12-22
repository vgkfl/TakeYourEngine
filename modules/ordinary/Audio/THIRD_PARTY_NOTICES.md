# Audio algorithm references

Spatial stereo blending and distance attenuation are adapted from Infernux,
commit `d9d094c818e392d12975ef30adabe2f58c6f0900`,
`cpp/infernux/function/audio/AudioMixer.h`.
Source: https://github.com/ChenlizheMe/Infernux

MIT License

Copyright (c) 2024-2026 Lizhe Chen

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

The low-pass filter uses the standard RBJ cookbook biquad equations. The
compressor is a local stereo-linked peak-envelope implementation; no Godot
runtime or ownership mechanism is embedded in this module.
