"""Xbox representations of game resource files, shared by stock staging
(stage_assets.py, shrink_cpu_textures.py, write_image_sizes.py) and mod
package conversion (stage_mods.py).

Stock files and mod files go through the same functions, so a change to how
the Xbox stores a resource changes both. When such a change alters what a
converted mod package contains, raise XBOX_FORMAT together with
JPB_XBOX_MOD_FORMAT in xbox/src/mods_xbox.h: the game then rejects packages
converted by an older tool and asks for them to be converted again.
"""
from dataclasses import dataclass, field
import hashlib
import math
from pathlib import Path, PurePosixPath
import shutil
import struct

import numpy as np
from PIL import Image
import soundfile as sf
from scipy.ndimage import distance_transform_edt
from scipy.signal import resample_poly

from bc1 import encode as encode_bc1

XBOX_FORMAT = 3  # 2: model BC1 marks black texels transparent; premultiplied alpha shrink
# 3: colour-keyed model/effect/default copies keep their black key after shrink
IMAGE_SUFFIXES = ('.tga', '.png', '.bmp', '.jpg', '.jpeg')
# World and model textures use normalized UVs; only 2D screen art is cut in
# authored pixel coordinates and needs its authored size recorded.
SCREEN_ROOTS = ('front/', 'platform/', 'effects/', 'default/')


@dataclass
class Limits:
    max_texture: int = 128
    front_texture: int = 256
    gpu_world_texture: int = 256
    gpu_model_texture: int = 256
    ui_quality: dict = field(default_factory=dict)  # lower-case path -> cap
    gpu_levels: set | None = None  # None: every level
    # Mod characters often map a whole body onto one large atlas where stock
    # characters spread it over several textures; at the stock cap such an
    # atlas loses most of its detail. When set, model textures above 512 px
    # keep half their source size (2048 -> 1024, 1024 -> 512).
    model_atlas_detail: bool = False


def gpu_model_limit(source_size, limits):
    """BC1 size cap for a model texture whose larger side is source_size."""
    if limits.model_atlas_detail and source_size > 512:
        return max(limits.gpu_model_texture, min(1024, source_size // 2))
    return limits.gpu_model_texture


IMA_STEPS = [
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
    11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767]
IMA_INDEX = [-1, -1, -1, -1, 2, 4, 6, 8]
IMA_BLOCK_ALIGN = 1024
IMA_BLOCK_FRAMES = (IMA_BLOCK_ALIGN - 4) * 2 + 1


def pcm16(samples):
    """Float samples to int16 as libsndfile writes PCM_16."""
    return np.clip(np.round(samples * 32767.0), -32768, 32767).astype(np.int16)


def ima_adpcm_blocks(samples):
    """Standard WAV IMA ADPCM (mono) blocks of IMA_BLOCK_ALIGN bytes. Each
    block starts from its first sample; the step index carries across."""
    values = samples.tolist()
    frames = len(values)
    blocks = max(1, -(-frames // IMA_BLOCK_FRAMES))
    values += [values[-1] if values else 0] * (blocks * IMA_BLOCK_FRAMES - frames)
    out = bytearray()
    index = 0
    steps = IMA_STEPS
    table = IMA_INDEX
    for b in range(blocks):
        base = b * IMA_BLOCK_FRAMES
        predictor = values[base]
        out += struct.pack('<hBB', predictor, index, 0)
        nibbles = []
        for value in values[base + 1:base + IMA_BLOCK_FRAMES]:
            step = steps[index]
            diff = value - predictor
            code = 0
            if diff < 0:
                code = 8
                diff = -diff
            delta = step >> 3
            if diff >= step:
                code |= 4
                diff -= step
                delta += step
            half = step >> 1
            if diff >= half:
                code |= 2
                diff -= half
                delta += half
            quarter = step >> 2
            if diff >= quarter:
                code |= 1
                delta += quarter
            predictor = predictor - delta if code & 8 else predictor + delta
            predictor = 32767 if predictor > 32767 else -32768 if predictor < -32768 else predictor
            index += table[code & 7]
            index = 0 if index < 0 else 88 if index > 88 else index
            nibbles.append(code)
        out += bytes(nibbles[i] | (nibbles[i + 1] << 4) for i in range(0, len(nibbles), 2))
    return bytes(out), frames


def write_ima_adpcm_wav(target, samples, rate):
    data, frames = ima_adpcm_blocks(samples)
    avg = rate * IMA_BLOCK_ALIGN // IMA_BLOCK_FRAMES
    fmt = struct.pack('<HHIIHHHH', 0x11, 1, rate, avg, IMA_BLOCK_ALIGN, 4, 2, IMA_BLOCK_FRAMES)
    body = (b'WAVE' + b'fmt ' + struct.pack('<I', len(fmt)) + fmt +
            b'fact' + struct.pack('<II', 4, frames) +
            b'data' + struct.pack('<I', len(data)) + data + (b'\0' if len(data) & 1 else b''))
    Path(target).parent.mkdir(parents=True, exist_ok=True)
    Path(target).write_bytes(b'RIFF' + struct.pack('<I', len(body)) + body)


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def has_alpha(image):
    return 'A' in image.getbands() or (image.mode == 'P' and 'transparency' in image.info)


def shrink(image, limit):
    """Reduce image in place to fit limit x limit.

    For images with alpha, colour and alpha are reduced separately: alpha
    averages normally, colour comes only from the solid part of the image
    (alpha >= 250) and is then extended outward under every softer texel.
    Cut-out art often carries a dark matte along its soft edge; a few texels
    at full size, it becomes a whole dark outline once reduced 8-16x."""
    if not has_alpha(image):
        image.thumbnail((limit, limit), Image.Resampling.LANCZOS)
        return image
    rgba = image.convert('RGBA')
    if max(rgba.size) <= limit:
        return bleed(rgba, 0)
    size = rgba.copy()
    size.thumbnail((limit, limit))
    size = size.size
    array = np.asarray(rgba).astype(np.float32)
    solid = (array[:, :, 3] >= 250).astype(np.float32)
    def reduce(channel):
        return np.asarray(Image.fromarray(channel, 'F').resize(size, Image.Resampling.BOX))
    weight = reduce(solid)
    colour = np.stack([reduce(array[:, :, c] * solid) for c in range(3)], axis=2)
    alpha = np.asarray(rgba.getchannel('A').resize(size, Image.Resampling.LANCZOS))
    out = np.zeros((size[1], size[0], 4), np.uint8)
    valid = weight > 1e-3
    out[valid, :3] = np.clip(colour[valid] / weight[valid, None] + 0.5, 0, 255)
    out[:, :, 3] = alpha
    if not valid.any():
        return image.convert('RGBA').resize(size, Image.Resampling.LANCZOS)
    _, (rows, cols) = distance_transform_edt(~valid, return_indices=True)
    out[~valid, :3] = out[rows[~valid], cols[~valid], :3]
    return Image.fromarray(out, 'RGBA')


def shrink_surface(image, limit):
    """shrink() for model and world surfaces. Many are stored with an alpha
    channel that is fully opaque; those have no cut-out edge to protect and
    keep the sharper plain filter."""
    if has_alpha(image) and image.convert('RGBA').getchannel('A').getextrema()[0] == 255:
        image.thumbnail((limit, limit), Image.Resampling.LANCZOS)
        return image
    return shrink(image, limit)


def bleed(rgba, threshold=0):
    """Give texels with alpha <= threshold their nearest other texel's colour,
    so filtering at cut-out edges does not pull in hidden black."""
    array = np.asarray(rgba).copy()
    hidden = array[:, :, 3] <= threshold
    if not hidden.any() or hidden.all():
        return rgba
    _, (rows, cols) = distance_transform_edt(hidden, return_indices=True)
    array[hidden, :3] = array[rows[hidden], cols[hidden], :3]
    return Image.fromarray(array, 'RGBA')


def colour_keyed(rel):
    """Model, effect and default textures that are not a_/p_ (transparency
    classes) draw opaque on PC, where PixelShader.hlsl discards black
    texels; the Xbox reproduces that with a black colour key."""
    parts = [part.lower() for part in PurePosixPath(rel).parts]
    name = parts[-1]
    if parts[:2] == ['level', '3ds']:
        # PlayStation-era cube-world pages (Mini2): black is transparent.
        return True
    return (parts[0] in ('model', 'effects', 'default') and
            not name.startswith('a_') and not name.startswith('p_'))


def keep_black(small, full):
    """Restore the black key that shrink()'s colour bleed overwrote: texels
    that were mostly black at full size stay pure black."""
    small = small.convert('RGBA') if 'A' in small.getbands() else small.convert('RGB')
    array = np.asarray(small).copy()
    mask = black_mask(full, small.size)
    if not mask.any():
        return small
    array[mask, :3] = 0
    return Image.fromarray(array, small.mode)


def black_mask(image, size):
    """Texels the PC model shader discards (black RGB), at the BC1 size.

    Built from the full-size source so downscaling does not blur black
    regions into near-black that would stay visible."""
    rgb = np.asarray(image.convert('RGB'), dtype=np.uint8)
    black = Image.fromarray(((rgb.max(axis=2) == 0) * 255).astype(np.uint8))
    return np.asarray(black.resize(size, Image.Resampling.BOX)) >= 128


def model_bc1(image, limit):
    """BC1 payload for a model texture, black texels transparent."""
    full = image.copy()
    image = shrink_surface(image.copy(), limit)
    return encode_bc1(image, black_mask(full, image.size)), image.size


def convert(source, target, rel, limits):
    """Write the Xbox form of one resource; rel is relative to res/.

    Returns the staging record. A BC1 copy (<name>.xbt) is written beside
    opaque model and world textures for the GPU renderer."""
    source, target, rel = Path(source), Path(target), PurePosixPath(rel)
    target.parent.mkdir(parents=True, exist_ok=True)
    record = {'path': rel.as_posix(), 'sourceBytes': source.stat().st_size}
    original_hash = sha256(source)
    record['sourceSha256'] = original_hash
    suffix = source.suffix.lower()
    parts = [part.lower() for part in rel.parts]
    if suffix in IMAGE_SUFFIXES:
        with Image.open(source) as im:
            record['originalSize'] = list(im.size)
            gpu_image = im.copy()
            default_limit = (limits.front_texture if parts[0] == 'front'
                             else limits.max_texture)
            limit = limits.ui_quality.get(rel.as_posix().lower(), default_limit)
            full = im.copy()
            im = shrink(im, limit)
            if colour_keyed(rel):
                im = keep_black(im, full)
            record['stagedSize'] = list(im.size)
            # Uncompressed TGA remains compatible with the native reader.
            if suffix == '.tga':
                im.convert('RGBA' if 'A' in im.getbands() else 'RGB').save(target, compression=None)
            else:
                im.save(target)
        gpu_limit = None
        if suffix == '.tga' and parts[0] == 'model':
            gpu_limit = gpu_model_limit(max(record['originalSize']), limits)
        elif (len(parts) >= 4 and suffix == '.tga' and parts[:2] == ['level', 'jpx'] and
              (limits.gpu_levels is None or parts[2] in limits.gpu_levels)):
            gpu_limit = limits.gpu_world_texture
        if gpu_limit is not None:
            gpu_target = target.with_suffix('.xbt')
            if gpu_target.exists():
                gpu_target.unlink()
            try:
                if parts[0] == 'model':
                    # PC PixelShader.hlsl discards black model texels.
                    compressed, (width, height) = model_bc1(gpu_image, gpu_limit)
                else:
                    gpu_image = shrink_surface(gpu_image, gpu_limit)
                    compressed = encode_bc1(gpu_image)
                    width, height = gpu_image.size
            except ValueError:
                pass  # Alpha and irregular dimensions keep the existing RGBA path.
            else:
                gpu_target.write_bytes(struct.pack('<4sIII', b'XBT1', width, height,
                                                   len(compressed)) + compressed)
                record['gpuTexture'] = rel.with_suffix('.xbt').as_posix()
                record['gpuSize'] = [width, height]
                record['gpuBytes'] = gpu_target.stat().st_size
                record['gpuSha256'] = sha256(gpu_target)
    elif suffix == '.wav' and parts[:2] == ['sound', 'sfx']:
        # Sound effects are prepared in the mixer's rate. Mono sources (all
        # but one) become 4-bit IMA ADPCM so a level's whole bank stays
        # resident in memory (audio.c); the stereo source stays PCM_16.
        info = sf.info(str(source))
        audio, rate = sf.read(str(source), dtype='float32', always_2d=True)
        if rate != 48000:
            divisor = math.gcd(rate, 48000)
            audio = resample_poly(audio, 48000 // divisor, rate // divisor, axis=0)
        if audio.shape[1] == 1:
            write_ima_adpcm_wav(target, pcm16(audio[:, 0]), 48000)
            record['audioConversion'] = (
                f'{info.subtype} {info.samplerate}Hz 1ch to IMA ADPCM 48000Hz 1ch')
        elif audio.shape[1] == 2:
            sf.write(str(target), audio, 48000, format='WAV', subtype='PCM_16')
            record['audioConversion'] = (
                f'{info.subtype} {info.samplerate}Hz 2ch to PCM_16 48000Hz 2ch')
        else:
            raise RuntimeError(f'Unsupported SFX channels: {source}')
    elif suffix == '.wav' and sf.info(str(source)).subtype != 'PCM_16':
        info = sf.info(str(source))
        audio, rate = sf.read(str(source), dtype='float32')
        sf.write(str(target), audio, rate, format='WAV', subtype='PCM_16')
        record['audioConversion'] = f'{info.subtype} to PCM_16'
    else:
        shutil.copy2(source, target)
    record['stagedBytes'] = target.stat().st_size
    record['stagedSha256'] = sha256(target)
    if sha256(source) != original_hash:
        raise RuntimeError(f'Source changed during staging: {source}')
    return record


def shrink_cpu_copy(image_path, size):
    """Reduce the CPU copy of a texture the GPU draws from its BC1 file.

    Texture coordinates are normalized, so a smaller copy does not move
    them. Returns bytes saved, or None when the image is already small."""
    image_path = Path(image_path)
    with Image.open(image_path) as im:
        if max(im.size) <= size:
            return None
        before = image_path.stat().st_size
        mode = 'RGBA' if 'A' in im.getbands() else 'RGB'
        full = im.convert(mode)
        small = shrink(full.copy(), size)
        if colour_keyed(image_path.relative_to(image_path.parents[2]).as_posix()):
            small = keep_black(small, full)
    if image_path.suffix.lower() == '.tga':
        small.save(image_path, compression=None)
    else:
        small.save(image_path)
    return before - image_path.stat().st_size, list(small.size)


def cpu_copy_candidates(directory):
    """Images in directory that have a BC1 sibling."""
    directory = Path(directory)
    stems = {x.stem.lower() for x in directory.glob('*.xbt')}
    return [p for p in sorted(directory.iterdir())
            if p.suffix.lower() in ('.tga', '.png', '.bmp') and p.stem.lower() in stems]


def screen_size_line(record):
    """'<path> <width> <height>' for a reduced screen image, else None."""
    path = record['path'].replace('\\', '/')
    original, staged = record.get('originalSize'), record.get('stagedSize')
    if not original or not staged or original == staged:
        return None
    if not path.lower().startswith(SCREEN_ROOTS):
        return None
    return f'{path.lower()} {original[0]} {original[1]}'
