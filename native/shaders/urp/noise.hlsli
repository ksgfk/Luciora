#ifndef LUCIORA_URP_NOISE
#define LUCIORA_URP_NOISE

// Toroidal 16x16 void-and-cluster ranks (Gaussian sigma 1.5), four ranks per word.
// Cranley-Patterson rotation advances the sequence independently of camera movement.
float urpBlueNoise(uint2 pixel, uint frame) {
    static const uint ranks[64] = {
        0xd785c52au, 0x75268a36u, 0xf914b9f1u, 0x91468167u, 0xb81eeb68u, 0xce11ee53u, 0x4e7b9f3fu, 0xb5ef1cd0u,
        0x04964ca6u, 0xac62c3a1u, 0x0ae75d1du, 0x085c38a4u, 0xdb7330ddu, 0xff2d7e43u, 0xc12fcb8cu, 0x7ac9e38fu,
        0x60f6bc17u, 0x499be425u, 0x55ae7403u, 0x9a45206du, 0xa93b8654u, 0x69b60eccu, 0x1242ecd3u, 0xf2b482fcu,
        0x8d07d427u, 0x35ea7651u, 0xd9992287u, 0x6a0134bbu, 0xfab172e8u, 0x5919952eu, 0x7c61abc2u, 0xa7d1944fu,
        0x641f4a8bu, 0xf3a2dcc4u, 0x10f73a06u, 0x3c5eed29u, 0x83e1ca0cu, 0x806c4113u, 0xc690de4du, 0xbe1679adu,
        0xa8379e5bu, 0xcf28b758u, 0x567123b2u, 0xfe9cd63eu, 0x09f07824u, 0x0f92f5d5u, 0x05d29d63u, 0x843165e9u,
        0x4b66c0e5u, 0xe6397088u, 0x8933fd47u, 0x48b01abau, 0x1baf3202u, 0xbfa521c8u, 0x52aa187fu, 0xcd93f477u,
        0x98df7da3u, 0x005f44fbu, 0xe2c76bd8u, 0x6e572c0bu, 0x0d5a40f8u, 0x97e0b36fu, 0x3d8e2b50u, 0x15dabda0u
    };
    uint index = (pixel.x & 15) + ((pixel.y & 15) << 4);
    uint rank = (ranks[index >> 2] >> ((index & 3u) * 8)) & 255;
    return frac((rank + .5) / 256 + (frame & 4095) * .61803398875);
}
#endif
