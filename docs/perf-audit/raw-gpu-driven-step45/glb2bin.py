import json,struct,sys,numpy as np
def lade(p):
    d=open(p,'rb').read(); l=struct.unpack_from('<I',d,12)[0]; j=json.loads(d[20:20+l]); o=20+l+8; T={5126:'<f4',5125:'<u4',5123:'<u2'}; K={'VEC3':3,'VEC2':2,'SCALAR':1}
    def acc(i): a=j['accessors'][i]; b=j['bufferViews'][a['bufferView']]; n=a['count']*K[a['type']]; return np.frombuffer(d,T[a['componentType']],n,o+b.get('byteOffset',0)+a.get('byteOffset',0)).reshape(-1,K[a['type']])
    return [(acc(p['attributes']['POSITION']),acc(p['attributes']['NORMAL']),acc(p['attributes']['TEXCOORD_0']),acc(p['indices']).ravel()) for m in j['meshes'] for p in m['primitives']]
for a in sys.argv[1:]:
    n,p=a.split('=',1); P=max(lade(p),key=lambda q:len(q[3])); V=np.concatenate([P[0],P[1],P[2]],1).astype('<f4'); I=P[3].astype('<u4'); open(n+'.bin','wb').write(struct.pack('<II',len(V),len(I))+V.tobytes()+I.tobytes()); print(n,len(I)//3)
