# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Content checks for the fixed Raiders hub benchmark, separate from FPS."""
from pathlib import Path


def check_hub_scene(path):
    with Path(path).open('rb') as stream:
        if stream.readline().strip() != b'P6':
            raise ValueError('benchmark screenshot must be a P6 PPM')
        width, height = map(int, stream.readline().split())
        if stream.readline().strip() != b'255' or width < 32 or height < 32:
            raise ValueError('invalid benchmark screenshot header')
        pixels = stream.read()
    if len(pixels) != width * height * 3:
        raise ValueError('truncated benchmark screenshot')

    green = total = 0
    for y in range(int(height * .915), int(height * .945)):
        for x in range(int(width * .08), int(width * .28)):
            at = 3 * (y * width + x)
            red, g, blue = pixels[at:at + 3]
            green += g > 190 and blue > 100 and red < 140
            total += 1
    hud = green / total
    if hud <= .45:
        raise ValueError(f'hub HUD missing: {hud:.4f}')

    # The HUD can survive a broken restored 3D scene. Sample the world away
    # from the HUD too; a nearly black world must never qualify FPS.
    visible = total = 0
    for y in range(height // 5, 4 * height // 5, 4):
        for x in range(width // 5, 4 * width // 5, 4):
            at = 3 * (y * width + x)
            visible += max(pixels[at:at + 3]) >= 8
            total += 1
    world = visible / total
    if world <= .4:
        raise ValueError(f'hub world missing despite visible HUD: {world:.4f}')
    return dict(width=width, height=height, hub_hud_pixel_ratio=hud, world_nonblack_ratio=world)
