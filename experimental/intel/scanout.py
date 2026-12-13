"""Q35 low RAM only. Validate the PE_state surface against QEMU before publishing."""
import os


def configure(args, work):
    video = os.environ.get('PT_VIDEO', 'std')
    if video == 'std':
        return False
    if video != 'ramfb':
        raise SystemExit('PT_VIDEO must be std or ramfb')
    if os.environ.get('PT_RESOLUTION', '1024x768') != '1024x768':
        raise SystemExit('ramfb supports only 1024x768 in this firmware')
    if os.environ.get('PT_RAM_MB', '2048') != '2048':
        raise SystemExit('ramfb requires 2048 MiB for linear low RAM')
    args[args.index('-m') + 1] = '2048'
    args[args.index('-machine') + 1] += ',memory-backend=ram'
    args.extend(['-vga', 'none', '-device', 'ramfb', '-object',
                 'memory-backend-file,id=ram,size=2048M,share=on,mem-path=' + str(work / 'guest.ram')])
    return True


def verify(monitor, work, framebuffer):
    base, stride, width, height, depth = framebuffer
    if (stride, width, height, depth) != (4096, 1024, 768, 32) or not 0 < base <= 2**31 - stride*height:
        raise ValueError('Unexpected ramfb geometry or physical address')
    capture = work / 'verify.ppm'
    monitor.command('stop')
    try:
        monitor.command('screendump', filename=str(capture))
        with (work / 'guest.ram').open('rb') as ram:
            ram.seek(base)
            pixels = ram.read(stride * height)
    finally:
        monitor.command('cont')
    if len(pixels) != stride * height:
        raise ValueError('Incomplete shared framebuffer')
    rgb = bytearray(width * height * 3)
    for channel in range(3):
        rgb[channel::3] = pixels[2-channel::4]
    if capture.read_bytes() != b'P6\n1024 768\n255\n' + rgb or rgb.count(rgb[0]) == len(rgb):
        return False
    stage = work / 'offset.tmp'
    stage.write_text(str(base))
    stage.replace(work / 'offset')
    print('PASS: shared RAM matches all 786432 QEMU display pixels', flush=True)
    return True
