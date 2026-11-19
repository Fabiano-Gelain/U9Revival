"""Temporal-noise checks on a game video (NVIDIA overlay recording, camera still).

Usage: python tools/video_blink.py <video.mp4>
Prints, per screen strip (left/right/top/above HUD/center), the frames whose gray value jumps for a single
frame (differs from both neighbours in the same direction, strip mean > 2 levels). Needs ffmpeg on PATH."""
import subprocess, numpy as np, sys
W,H=1280,720
p=subprocess.Popen(['ffmpeg','-v','error','-i',sys.argv[1],'-vf','scale=1280:720:flags=area','-f','rawvideo','-pix_fmt','gray','-'],stdout=subprocess.PIPE)
fr=[]
while True:
  b=p.stdout.read(W*H)
  if len(b)<W*H: break
  fr.append(np.frombuffer(b,np.uint8).reshape(H,W))
F=np.stack(fr).astype(np.float32); n=len(F)
strips={'left':(slice(40,600),slice(0,24)),'right':(slice(40,600),slice(1256,1280)),'top':(slice(24,48),slice(100,1180)),'above HUD':(slice(580,605),slice(330,950)),'center':(slice(200,400),slice(500,780))}
for k,(ys,xs) in strips.items():
  S=F[:,ys,xs]
  # blink = frame differs from both neighbours in the same direction
  a=S[1:-1]-S[:-2]; b=S[1:-1]-S[2:]
  bl=np.where(np.sign(a)==np.sign(b),np.minimum(np.abs(a),np.abs(b)),0).mean((1,2))
  ev=np.where(bl>2)[0]+1
  print('%-10s blink frames (mean one-frame spike >2): %d  e.g. %s  max %.1f'%(k,len(ev),ev[:12].tolist(),bl.max()))
