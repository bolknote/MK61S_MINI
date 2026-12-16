#!/usr/bin/env python3
"""Lay out a supported MKA model and its fixed layer schedule for Tang SDRAM."""

import argparse
from hashlib import sha256
import json
import math
from pathlib import Path
import struct
import zlib

WORDS = struct.Struct("<IIII")
EMBED, NORM, MATRIX, ROTARY, STORE_KV, ATTENTION, ADD, SILU, CLASSIFIER, HALT = range(1, 11)
TERNARY_MATRIX = 11
W3A3_MATRIX = 12
X, N, Q, K, V, A, O, GATE, UP, SCORES = 0, 128, 256, 384, 448, 512, 640, 768, 1152, 1536
CACHE_BASE = 0x220000
HEAD_OPERATION = 0x100
PACKAGE_MAGIC = 0x314B544D  # Matches the FEATURES reply and the PicoCalc loader.
TERNARY_PACKAGE_MAGIC = 0x324B544D
IMAGE_MAGIC = 0x32474E54
TERNARY_IMAGE_MAGIC = 0x33474E54
W3A3_IMAGE_MAGIC = 0x34474E54
W3A3_PACKAGE_MAGIC = 0x334B544D
PACKED_W3A3_IMAGE_MAGIC = 0x35474E54
PACKED_W3A3_PACKAGE_MAGIC = 0x344B544D
COMPACT_W3A3_IMAGE_MAGIC = 0x36474E54
COMPACT_W3A3_PACKAGE_MAGIC = 0x354B544D


def nibble_group(data):
    codes = bytearray(16)
    for j in range(32):
        quartet, lane = divmod(j, 4)
        shift = (quartet % 2)*4 + lane
        code = sum(((data[plane*4 + quartet//2] >> shift) & 1) << plane for plane in range(4))
        codes[j//2] |= code << (4*(j % 2))
    return codes


def read_model(source):
    if len(source) < 128:
        raise ValueError("Truncated MKA header")
    header = struct.unpack_from("<32I", source)
    if (source[:8] != b"M61AI01\0" or header[2] not in (1, 2) or header[3] != len(source) or
            header[31] != zlib.crc32(source[:124]) or header[29] != zlib.crc32(source[128:])):
        raise ValueError("Invalid MKA package or CRC")
    layers, hidden, hidden_ff, heads, kv_heads, dim, vocab, context, bos, _, epsilon = header[4:15]
    if (hidden, hidden_ff, heads, kv_heads, dim, context) != (128, 384, 4, 2, 32, 1024):
        raise ValueError("Tang pipeline uses 128/384 channels, 4/2 heads of 32 and 1024 positions")
    if not 0 < layers <= 10 or not 0 < vocab < 65536:
        raise ValueError("Model dimensions exceed the reserved SDRAM layout")
    table_end = header[15] + (layers*11+2)*32
    if not 128 <= header[15] < table_end <= len(source):
        raise ValueError("Truncated tensor table")
    tensors = list(struct.iter_unpack("<8I", source[header[15]:table_end]))
    return header, tensors, table_end


def ffn_tensor(index):
    return index >= 2 and (index - 2) % 11 in (8, 9, 10)


def q4_matrix(tensor):
    rows, cols, bits, layout, _, _, size, scale_size = tensor
    return (bits == 4 and layout in (0, 256) and rows > 0 and cols > 0 and cols % 32 == 0
            and size == rows*cols//2 and scale_size == rows*cols//16)


def q4_codes(group):
    packed = int.from_bytes(group, "little")
    return [(packed >> (4*i)) & 15 for i in range(32)]


def fit_ternary(codes, scale):
    if not math.isfinite(scale) or scale < 0:
        raise ValueError("Invalid FFN weight scale")
    if all(code in (7, 8, 9) for code in codes):
        return codes, scale
    # For a fixed nonzero count, keep the largest magnitudes. Fit their
    # common scale by least squares and choose the threshold with least error.
    counts = [0]*9
    for code in codes:
        counts[abs(code-8)] += 1
    total = used = best_total = best_used = threshold = 0
    for magnitude in range(8, 0, -1):
        used += counts[magnitude]
        total += counts[magnitude]*magnitude
        if used and (best_used == 0 or total**2*best_used > best_total**2*used):
            best_total, best_used, threshold = total, used, magnitude
    fitted = min(65504, scale*best_total/best_used)
    trits = [8 if abs(code-8) < threshold else 7 if code < 8 else 9 for code in codes]
    return trits, fitted


def ternarize_ffn(source):
    """Keep trits in the existing MKA Q4 encoding for local INT8 inference."""
    header, tensors, table_end = read_model(source)
    if header[2] != 1:
        raise ValueError("A v2 MKA already contains trained ternary weights and activation semantics")
    weights_end = min(header[i] for i in (16, 17, 19, 20, 22, 24, 26))
    ranges = sorted((offset, offset+length) for t in tensors
                    for offset, length in ((t[4], t[6]), (t[5], t[7])) if length)
    if (weights_end > len(source) or
            any(not table_end <= start < end <= weights_end for start, end in ranges) or
            any(end > following for (_, end), (following, _) in zip(ranges, ranges[1:]))):
        raise ValueError("Overlapping tensor or metadata regions")
    out = bytearray(source)
    for index, tensor in enumerate(tensors):
        if not ffn_tensor(index):
            continue
        if not q4_matrix(tensor):
            raise ValueError(f"Expected Q4 at FFN tensor {index}")
        _, _, _, layout, data, scale, size, _ = tensor
        for group in range(size//16):
            offset, scale_offset = data+group*16, scale+group*2
            chunk = source[offset:offset+16]
            binary16, = struct.unpack_from("<e", source, scale_offset)
            codes, fitted_scale = fit_ternary(q4_codes(nibble_group(chunk) if layout else chunk), binary16)
            if layout:
                # The reference package retains the original bit-plane packing.
                encoded = bytes(sum(((codes[base+j] >> plane) & 1) << j for j in range(8))
                                for plane in range(4) for base in range(0, 32, 8))
            else:
                encoded = bytes(codes[j] | (codes[j+1] << 4) for j in range(0, 32, 2))
            out[offset:offset+16] = encoded
            struct.pack_into("<e", out, scale_offset, fitted_scale)
    struct.pack_into("<I", out, 116, zlib.crc32(out[128:]))
    struct.pack_into("<I", out, 124, zlib.crc32(out[:124]))
    return bytes(out)


def compact_scale_code(source, offset):
    value, = struct.unpack_from("<e", source, offset)
    if not math.isfinite(value) or value < 0:
        raise ValueError("Invalid compact FFN weight scale")
    # Widening a binary16 is exact. Its binary32 encoding has 13 trailing
    # zero bits, including for half-precision subnormals.
    return struct.unpack("<I", struct.pack("<f", value))[0] >> 13


def compact_matrix(source, tensor, scale_base):
    rows, cols, _, layout, data, scales, size, _ = tensor
    if cols % 64 or rows * cols != 2 * size:
        raise ValueError("Compact FFN rows must contain whole 64-weight blocks")
    output = bytearray()
    for pair in range(size // 32):
        digits = []
        for half in range(2):
            at = data + 32 * pair + 16 * half
            group = source[at:at+16]
            for code in q4_codes(nibble_group(group) if layout else group):
                if code not in (7, 8, 9):
                    raise ValueError("Non-ternary weight in compact FFN")
                digits.append((2, 0, 1)[code-7])
        digits.append(0)
        for j in range(0, 65, 5):
            a, b, c, d, e = digits[j:j+5]
            output.append(a + 3*b + 9*c + 27*d + 81*e)
        low = compact_scale_code(source, scales + 4*pair) - scale_base
        high = compact_scale_code(source, scales + 4*pair + 2) - scale_base
        output.extend((low | high << 12).to_bytes(3, "little"))
    return output


def pack(source, *, ternary_ffn=False, packed_trit_ffn=False, compact_trit_ffn=False):
    header, tensors, _ = read_model(source)
    w3a3 = header[2] == 2
    if w3a3 and ternary_ffn:
        raise ValueError("The packed W3/A8 layout uses a different activation quantizer")
    if (packed_trit_ffn or compact_trit_ffn) and not w3a3:
        raise ValueError("Packed W3/A3 requires trained ternary weights and activations in a v2 MKA")
    if compact_trit_ffn and packed_trit_ffn:
        raise ValueError("Choose one packed FFN format")
    layers, dim = header[4], header[9]
    vocab, context, bos, _, epsilon = header[10:15]

    image = bytearray(32)
    scale_base = 0
    if compact_trit_ffn:
        codes = []
        for index, tensor in enumerate(tensors):
            if not ffn_tensor(index):
                continue
            if not q4_matrix(tensor) or tensor[5] + tensor[7] > len(source):
                raise ValueError(f"Invalid compact FFN tensor {index}")
            codes.extend(compact_scale_code(source, offset)
                         for offset in range(tensor[5], tensor[5]+tensor[7], 2))
        scale_base = min(codes)
        if max(codes) - scale_base >= 4096:
            raise ValueError("FFN scales exceed a lossless 12-bit window; use --packed-trit-ffn")
    offsets = []
    for index, tensor in enumerate(tensors):
        _, _, bits, layout, data, scale, size, scale_size = tensor
        if data+size > len(source) or scale+scale_size > len(source):
            raise ValueError("Tensor exceeds the MKA package")
        compact = compact_trit_ffn and ffn_tensor(index)
        if compact:
            image.extend(bytes(-len(image) % 16))
        offsets.append(len(image)//4)
        ternary = (ternary_ffn or packed_trit_ffn) and ffn_tensor(index)
        if (ternary or (w3a3 and ffn_tensor(index))) and not q4_matrix(tensor):
            raise ValueError(f"Expected Q4-compatible trits at FFN tensor {index}")
        if compact:
            image += compact_matrix(source, tensor, scale_base)
        elif bits == 32 and not scale_size and size % 4 == 0:
            image += source[data:data+size]
        elif q4_matrix(tensor):
            for group in range(size//16):
                group_data = source[data+group*16:data+(group+1)*16]
                codes = nibble_group(group_data) if layout else group_data
                if ternary:
                    packed = 0
                    for j, code in enumerate(q4_codes(codes)):
                        if code not in (7, 8, 9):
                            raise ValueError(f"Non-ternary weight at FFN tensor {index}")
                        # 00 = 0, 01 = +1, 11 = -1. 10 is reserved.
                        packed |= (3 if code == 7 else code-8) << (j*2)
                    image += packed.to_bytes(8, "little")
                else:
                    if w3a3 and ffn_tensor(index) and any(c not in (7, 8, 9) for c in q4_codes(codes)):
                        raise ValueError(f"Non-ternary weight at v2 FFN tensor {index}")
                    image += codes
                image += struct.pack("<f", struct.unpack_from("<e", source, scale+group*2)[0])
        else:
            raise ValueError(f"Unsupported tensor {index}, bits={bits}, layout={layout}")

    rotary = len(image)//4
    table_size = context*dim*4
    if header[26]+table_size > len(source):
        raise ValueError("Rotary table exceeds the MKA package")
    image += source[header[26]:header[26]+table_size]
    schedule = len(image)//4

    def op(code, source=0, destination=0, address=0, width=0, rows=0):
        image.extend(WORDS.pack(code, source | destination << 16, address, width | rows << 16))

    op(EMBED, destination=X, address=offsets[0], width=128)
    ffn_opcode = W3A3_MATRIX if w3a3 else TERNARY_MATRIX if ternary_ffn else MATRIX
    # Store the common scale base in spare instruction bits. The tensor
    # address and the existing per-group arithmetic stay independent.
    if compact_trit_ffn:
        ffn_opcode |= scale_base << 13
    for layer in range(layers):
        base = 2+layer*11
        cache = CACHE_BASE//4 + layer*context*128
        op(NORM, X, N, offsets[base], 128, 1)
        op(MATRIX, N, Q, offsets[base+1], 128, 128)
        op(MATRIX, N, K, offsets[base+2], 128, 64)
        op(MATRIX, N, V, offsets[base+3], 128, 64)
        op(NORM, Q, Q, offsets[base+4], 32, 4)
        op(NORM, K, K, offsets[base+5], 32, 2)
        op(ROTARY, Q, Q, rotary, 32, 4)
        op(ROTARY, K, K, rotary, 32, 2)
        op(STORE_KV, K, address=cache, width=128)
        op(ATTENTION, Q, A, cache, 32, 4)
        op(MATRIX, A, O, offsets[base+6], 128, 128)
        op(ADD, O, X, width=128)
        op(NORM, X, N, offsets[base+7], 128, 1)
        op(ffn_opcode, N, GATE, offsets[base+8], 128, 384)
        op(ffn_opcode, N, UP, offsets[base+9], 128, 384)
        op(SILU, UP, GATE, width=384)
        op(ffn_opcode, GATE, O, offsets[base+10], 384, 128)
        op(ADD, O, X, width=128)
    op(NORM | HEAD_OPERATION, X, N, offsets[1], 128, 1)
    op(CLASSIFIER | HEAD_OPERATION, N, address=offsets[0], width=128, rows=vocab)
    op(HALT)
    if len(image) > CACHE_BASE:
        raise ValueError("Transposed weights collide with the KV cache")
    if compact_trit_ffn:
        magic = COMPACT_W3A3_IMAGE_MAGIC
    elif w3a3:
        magic = PACKED_W3A3_IMAGE_MAGIC if packed_trit_ffn else W3A3_IMAGE_MAGIC
    else:
        magic = TERNARY_IMAGE_MAGIC if ternary_ffn else IMAGE_MAGIC
    struct.pack_into("<8I", image, 0, magic, vocab, context, epsilon, schedule,
                     (len(image)//4-schedule)//4, bos, zlib.crc32(source))
    return image, dict(layers=layers, vocab=vocab, context=context, bos=bos,
                       model_sha256=sha256(source).hexdigest(), image_bytes=len(image),
                       image_crc32=f"{zlib.crc32(image):08x}", kv_base=CACHE_BASE,
                       kv_bytes=layers*context*512)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", type=Path)
    parser.add_argument("image", type=Path)
    parser.add_argument("--picocalc", action="store_true", help="Wrap the image as /AI/MODEL.TNG for MK61AI")
    formats = parser.add_mutually_exclusive_group()
    formats.add_argument("--ternary-ffn", action="store_true", help="Quantize and pack gate, up and down as ternary")
    formats.add_argument("--packed-trit-ffn", action="store_true",
                         help="Pack trained v2 MKA gate, up and down weights as 32 trits per 64-bit word")
    formats.add_argument("--compact-trit-ffn", action="store_true",
                         help="Pack 64 trained FFN weights and two exact scales in 16 bytes")
    parser.add_argument("--reference-mka", type=Path, help="Write the same weights in the CPU-compatible MKA format")
    args = parser.parse_args()
    if args.reference_mka and not args.ternary_ffn:
        parser.error("--reference-mka requires --ternary-ffn")
    if args.picocalc and args.ternary_ffn and not args.reference_mka:
        parser.error("Use --reference-mka to export the matching /AI/MODEL.MKA")
    outputs = [args.image]
    if args.picocalc:
        outputs.append(args.image.with_suffix(".TOK"))
    if args.reference_mka:
        outputs.append(args.reference_mka)
    if not args.picocalc:
        outputs.append(args.image.with_suffix(".json"))
    if len({p.resolve() for p in (args.model, *outputs)}) != len(outputs)+1:
        parser.error("Use separate paths for the source and each output")
    source = args.model.read_bytes()
    if args.ternary_ffn:
        source = ternarize_ffn(source)
    image, metadata = pack(source, ternary_ffn=args.ternary_ffn, packed_trit_ffn=args.packed_trit_ffn,
                           compact_trit_ffn=args.compact_trit_ffn)
    if args.compact_trit_ffn:
        metadata["weight_format"] = "compact-w3a3-ffn"
    if args.packed_trit_ffn:
        metadata["weight_format"] = "packed-w3a3-ffn"
    if args.ternary_ffn:
        metadata["weight_format"] = "ternary-ffn"
    args.image.parent.mkdir(parents=True, exist_ok=True)
    if args.picocalc:
        header_crc, = struct.unpack_from("<I", source, 124)
        header = struct.unpack_from("<32I", source)
        start, end = header[16], header[26]
        if not 128 <= start < end <= len(source):
            raise ValueError("Invalid MKA tokenizer extent")
        index = struct.pack("<6I", 0x314b544d, header_crc, len(source), start, end-start,
                            zlib.crc32(memoryview(source)[start:end]))
        args.image.with_suffix(".TOK").write_bytes(index + struct.pack("<I", zlib.crc32(index)))
        magic = {b"TNG2": PACKAGE_MAGIC, b"TNG3": TERNARY_PACKAGE_MAGIC,
                 b"TNG4": W3A3_PACKAGE_MAGIC, b"TNG5": PACKED_W3A3_PACKAGE_MAGIC,
                 b"TNG6": COMPACT_W3A3_PACKAGE_MAGIC}[bytes(image[:4])]
        image.extend(struct.pack("<4I", magic, header_crc, len(source), zlib.crc32(image)))
    if args.reference_mka:
        args.reference_mka.parent.mkdir(parents=True, exist_ok=True)
        args.reference_mka.write_bytes(source)
    args.image.write_bytes(image)
    if not args.picocalc:
        args.image.with_suffix(".json").write_text(json.dumps(metadata, indent=2)+"\n")
    print(json.dumps(metadata, indent=2))


if __name__ == "__main__":
    main()
