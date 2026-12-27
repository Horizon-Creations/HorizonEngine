import sys,struct,json,numpy as np
# parts of a glb with material, triangles; and typical components of the largest part
def load(p):
    d=open(p,'rb').read(); l=struct.unpack_from('<I',d,12)[0]; j=json.loads(d[20:20+l]); o=20+l+8; T={5126:'<f4',5125:'<u4',5123:'<u2'}; K={'VEC4':4,'VEC3':3,'VEC2':2,'SCALAR':1}
    def acc(i): a=j['accessors'][i]; b=j['bufferViews'][a['bufferView']]; n=a['count']*K[a['type']]; return np.frombuffer(d,T[a['componentType']],n,o+b.get('byteOffset',0)+a.get('byteOffset',0)).reshape(-1,K[a['type']])
    return j,[(q.get('material'),acc(q['attributes']['POSITION']),acc(q['attributes']['NORMAL']),acc(q['attributes']['TEXCOORD_0']),acc(q['indices']).ravel()) for m in j['meshes'] for q in m['primitives']]
j,P=load(sys.argv[1]); 
for m,p,n,u,i in P: print(j['materials'][m]['name'] if m is not None else None,len(i)//3, 'extent',np.ptp(p,0).round(2))
m,p,n,u,i=max(P,key=lambda q:len(q[4]))
q,inv=np.unique(p.round(6),axis=0,return_inverse=True); f=inv.ravel()[i].reshape(-1,3)
from scipy.sparse import coo_matrix; from scipy.sparse.csgraph import connected_components
g=coo_matrix((np.ones(len(f)*2),(np.r_[f[:,0],f[:,0]],np.r_[f[:,1],f[:,2]])),shape=(len(q),)*2); k,lab=connected_components(g,False); fl=lab[f[:,0]]; cnt=np.bincount(fl)
print('components',k)
for size in sorted(set(np.percentile(cnt,[10,50,75,90,97]).astype(int))):
    c=np.argmin(abs(cnt-size)); t=f[fl==c]; v=q[np.unique(t)]; e=np.linalg.norm(q[t]-q[np.roll(t,1,1)],axis=2).ravel(); print('comp tris',len(t),'verts',len(v),'extent',np.ptp(v,0).round(3),'edge mm p10/50/90',(np.percentile(e,[10,50,90])*1000).round(1)); 
    if len(v)<40: print((v-v.min(0)).round(3).tolist())
