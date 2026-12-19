from pathlib import Path
import os
import struct
import subprocess
import sys
import tempfile

def run(program,*args,env=None,ok=True,match=''):
    result=subprocess.run([program,*args],env=env,capture_output=True,text=True,timeout=45)
    if result.returncode != (0 if ok else 1) or match not in result.stdout+result.stderr:
        raise AssertionError((result.returncode,result.stdout[-512:],result.stderr[-512:]))

def check_late_snapshot(replay,capture,env):
    # ge_tests list 0 starts at 0x08900000. Copy one word to VRAM,
    # then overwrite its RAM source from a second word in the same list.
    commands=(0xb2901000,0xb3080001,0xb4000000,0xb5040001,0xee000000,0xea000001,
              0xb2901020,0xb4901000,0xb5080001,0xea000001,0x0f000000,0x0c000000)
    first,second=bytes.fromhex('11223344'),bytes.fromhex('55667788')
    with capture.open('r+b') as stream:
        _,_,state_size,vram_size,_=struct.unpack('=5I',stream.read(20))
        stream.seek(20+state_size)
        stream.write(struct.pack('=6Q',len(commands),0,0,0,0,0))
        stream.seek(vram_size,1)
        stream.write(first+bytes(vram_size-4))
        ram=stream.tell()
        stream.seek(ram+0x900000)
        stream.write(struct.pack('=12I',*commands))
        stream.seek(ram+0x901000)
        stream.write(first+bytes(28)+second)
    run(replay,capture,env=env,match='session_vram=1')
    # Model the v1 end-of-list RAM snapshot, independently of future recorder changes.
    with capture.open('r+b') as stream:
        stream.seek(ram+0x901000)
        stream.write(second)
    run(replay,capture,env=env,ok=False,match='first_vram_offset=0 last_vram_offset=3 changed_bytes=4')

def main(fixture,replay):
    with tempfile.TemporaryDirectory() as temp:
        env=os.environ.copy()
        env.pop('PSP_NATIVE_GE_CAPTURE',None)
        run(fixture,env=dict(env,PSP_NATIVE_GE_CAPTURE=f'{temp}|0|1'))
        capture=Path(temp)/'list-0.gecap'
        run(replay,capture,env=env,match='session_vram=1')
        run(replay,env=env,ok=False,match='at least one')
        run(replay,'--raster-memory','unknown',capture,env=env,ok=False,match='--raster-memory')
        run(replay,'--lanes','9',capture,env=env,ok=False,match='--lanes')
        # Change only the expected final VRAM, leaving input and every counter intact.
        with capture.open('r+b') as stream:
            _,_,state_size,vram_size,_=struct.unpack('=5I',stream.read(20))
            end=20+state_size+6*8+vram_size
            stream.seek(end+7)
            old=stream.read(1)
            stream.seek(end+7)
            stream.write(bytes([old[0]^1]))
        run(replay,capture,env=env,ok=False,match='first_vram_offset=7')
        run(replay,'--allow-vram-difference',capture,env=env,match='session_vram=0')
        run(replay,'--repeat','0',capture,env=env,ok=False,match='--repeat')
        check_late_snapshot(replay,capture,env)
        # Diagnostic mode must still reject mismatched command counters.
        with capture.open('r+b') as stream:
            stream.seek(20+state_size)
            stream.write(struct.pack('=Q',0))
        run(replay,'--allow-vram-difference',capture,env=env,ok=False,match='counters differ')
        with capture.open('r+b') as stream:
            stream.seek(12)
            stream.write(struct.pack('=I',vram_size-1))
        run(replay,capture,env=env,ok=False,match='capture memory size')
        capture.write_bytes(b'bad')
        run(replay,capture,env=env,ok=False,match='truncated header')

if __name__=='__main__':
    main(*sys.argv[1:])
