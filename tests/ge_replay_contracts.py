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

def make_legacy(path):
    # v1 is the same snapshot without the ordered command stream.
    with path.open('r+b') as stream:
        _,version,state_size,vram_size,ram_size=struct.unpack('=5I',stream.read(20))
        if version!=2:
            raise AssertionError('expected a new v2 recording')
        stream.seek(4)
        stream.write(struct.pack('=I',1))
        stream.truncate(20+state_size+6*8+2*vram_size+ram_size)

def check_mutable_command(replay,capture,env):
    # CALL a source-address setter twice. A GE transfer rewrites the subroutine
    # between calls, so the same PC must yield two different command words.
    main=(0x10080000,0xb3080001,0xb4000000,0xb5040001,0xee000000,
          0x0a900100,0xea000001,
          0xb2901020,0xb4900100,0xb5080001,0xea000001,
          0x0a900100,0xb4000010,0xb5040001,0xea000001,0x0f000000,0x0c000000)
    first,second=bytes.fromhex('11223344'),bytes.fromhex('55667788')
    with capture.open('r+b') as stream:
        _,_,state_size,vram_size,_=struct.unpack('=5I',stream.read(20))
        stream.seek(20+state_size)
        stream.write(struct.pack('=6Q',len(main)+4,0,0,0,0,0))
        stream.seek(vram_size,1)
        stream.write(first+bytes(12)+second+bytes(vram_size-20))
        ram=stream.tell()
        stream.seek(ram+0x900000)
        stream.write(struct.pack(f'={len(main)}I',*main))
        stream.seek(ram+0x900100)
        stream.write(struct.pack('=2I',0xb2901000,0x0b000000))
        stream.seek(ram+0x901000)
        stream.write(first+bytes(28)+struct.pack('=I',0xb2901040)+bytes(28)+second)
    output=capture.parent/'recorded'
    output.mkdir()
    run(replay,capture,env=dict(env,PSP_NATIVE_GE_CAPTURE=f'{output}|0|1'),match='session_vram=1')
    recorded=output/'list-0.gecap'
    run(replay,recorded,env=env,match='recorded_word_changes=1')
    run(replay,'--threaded','--repeat','2',recorded,capture,env=env,match='recorded_word_changes=1')
    with recorded.open('r+b') as stream:
        # Preserve all guest data. Corrupt only the last PC in the command trace.
        stream.seek(-8,2)
        tail=stream.read(8)
        stream.seek(-8,2)
        stream.write(bytes(4))
    run(replay,'--allow-vram-difference',recorded,env=env,ok=False,match='command address mismatch')
    with recorded.open('r+b') as stream:
        stream.seek(-8,2)
        stream.write(tail)
        stream.truncate(stream.tell()-1)
    run(replay,recorded,env=env,ok=False,match='command stream size')
    with recorded.open('r+b') as stream:
        stream.seek(20+state_size)
        stream.write(struct.pack('=Q',8*1024*1024+1))
    run(replay,recorded,env=env,ok=False,match='exceeds command limit')
    with recorded.open('r+b') as stream:
        stream.seek(20+state_size)
        stream.write(struct.pack('=Q',len(main)+4))
    make_legacy(recorded)
    run(replay,recorded,env=env,ok=False,match='changed_bytes=4')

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
    run(replay,'--watch-vram','0',capture,env=env,match='command=6 pc=0x08900014')
    run(replay,'--watch-vram','2097152',capture,env=env,ok=False,match='outside physical VRAM')
    run(replay,'--threaded','--watch-vram','0',capture,env=env,ok=False,match='requires synchronous')
    # Model the v1 end-of-list RAM snapshot, independently of future recorder changes.
    with capture.open('r+b') as stream:
        stream.seek(ram+0x901000)
        stream.write(second)
    run(replay,'--watch-vram','0',capture,env=env,ok=False,match='before=0 after=85')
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
        make_legacy(capture)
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
        check_mutable_command(replay,capture,env)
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
