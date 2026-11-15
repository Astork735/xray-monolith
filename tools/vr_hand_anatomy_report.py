import json,math,html,re,argparse
from pathlib import Path
parser=argparse.ArgumentParser(description='Render production HandRig anatomical diagnostics in canonical hand coordinates.')
parser.add_argument('input',type=Path)
parser.add_argument('output',type=Path)
args=parser.parse_args()
j=json.loads(args.input.read_text())
def dot(a,b):return sum(x*y for x,y in zip(a,b))
def cross(a,b):return [a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]]
names=['Neutral','Thumb only','Index only','Middle only','Ring only','Little only','CMC opposition only','Thumb flexion only','Opposition + flexion','Thumb/index pinch','Full fist']
svg=['<svg xmlns="http://www.w3.org/2000/svg" width="1000" height="2520" viewBox="0 0 1000 2520"><rect width="100%" height="100%" fill="#101724"/><style>text{fill:#e5eaf1;font:13px monospace}.head{font:bold 20px sans-serif}</style><text class="head" x="25" y="30">Stock skeleton: collision-free anatomical reference</text><text x="25" y="54">Both hands; palm view + side view. Not a rendered skin or collision acceptance test.</text>']
canonical=[]
for hand in j['hands']:
 side=hand['side']; palm=hand['palm']; index=hand['index'];forward=[x*(1 if side else -1) for x in cross(index,palm)]
 poses=[]
 for pose in hand['poses']:
  pts=[]
  row=pose['pose'];xbase=20+side*500;ybase=80+row*220
  svg.append(f'<text x="{xbase}" y="{ybase+16}">{"Right" if side else "Left"}: {names[row]}</text>')
  for d in pose['digits']:
   col=['#ef87ff','#75e799','#7abbff','#ffdd78','#ff9c72'][d['digit']]
   for joint in d['joints']:
    a=joint['p'];b=joint['tip'];pts.extend([[dot(a,forward),dot(a,index),dot(a,palm)],[dot(b,forward),dot(b,index),dot(b,palm)]])
    for view in (0,1):
     def proj(v):return xbase+115+view*240+dot(v,index if view==0 else palm)*1250,ybase+185-dot(v,forward)*1000
     ax,ay=proj(a);bx,by=proj(b)
     svg.append(f'<line x1="{ax:.2f}" y1="{ay:.2f}" x2="{bx:.2f}" y2="{by:.2f}" stroke="{col}" stroke-width="3"/><circle cx="{ax:.2f}" cy="{ay:.2f}" r="2.5" fill="white"/>')
  poses.append(pts)
 canonical.append(poses)
svg.append('</svg>')
args.output.write_text('\n'.join(svg))
max_error=max(math.dist(a,b) for pa,pb in zip(*canonical) for a,b in zip(pa,pb))
print('Maximum canonical left/right coordinate discrepancy:',max_error*1000,'mm')
assert max_error<0.0002
args.output.with_suffix('.json').write_text(json.dumps({'canonical_symmetry_max_mm':max_error*1000,'hands':2,'poses_per_hand':11,'digits_per_hand':5,'joints_per_digit':3,'collision_involved':False},indent=2))
