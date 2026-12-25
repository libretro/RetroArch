/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (xxhash_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* XXH32, XXH64 and XXH3 (64-bit) against xxHash's own values: the ones its
 * sanity check holds, over the buffer it fills, and more made with
 * xxHash 0.8.1 over the same buffer, longer, for the lengths around
 * each of XXH3's turns and for many blocks. XXH32 and XXH64 are taken in
 * one call and in pieces of every size; XXH3's long inputs go through each path
 * this CPU can run, which must all agree with each other at every
 * length up to three blocks and at every alignment. XXH3 taken in
 * pieces must be what it is in one call, through each path, for the
 * vectors and for every length to three blocks, split anywhere. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <encodings/xxh32.h>
#include <encodings/xxh64.h>

/* the paths themselves, which xxh3_64() chooses between */
#include "../../../encodings/encoding_xxh3.c"

#define PRIME32 2654435761U
#define PRIME64 11400714785074694797ULL
#define BUF_LEN 100000

typedef struct
{
   uint32_t len;
   uint64_t seed;
   uint64_t hash;
} vec_t;

typedef struct
{
   uint32_t len;
   uint32_t seed;
   uint32_t hash;
} vec32_t;

typedef struct
{
   uint32_t len;
   uint64_t seed;
   uint64_t lo;
   uint64_t hi;
} vec128_t;

/* XSUM_XXH32_testdata, then more */
static const vec32_t xxh32_spec[] = {
   {      0,          0, 0x02CC5D05U },
   {      0,    PRIME32, 0x36B78AE7U },
   {      1,          0, 0xCF65B03EU },
   {      1,    PRIME32, 0xB4545AA4U },
   {     14,          0, 0x1208E7E2U },
   {     14,    PRIME32, 0x6AF1D1FEU },
   {    222,          0, 0x5BD11DBDU },
   {    222,    PRIME32, 0x58803C5FU },
   {      3, 0x00000000U, 0xC23884F5U },
   {      3, 0x9E3779B1U, 0x1A269947U },
   {      3, 0x01234567U, 0x1D69BDC8U },
   {      4, 0x00000000U, 0xA9DE7CE9U },
   {      4, 0x9E3779B1U, 0x2BAAFE83U },
   {      4, 0x01234567U, 0xFD8A2B1EU },
   {     15, 0x00000000U, 0x6B859E14U },
   {     15, 0x9E3779B1U, 0xAD53090DU },
   {     15, 0x01234567U, 0x6310FE36U },
   {     16, 0x00000000U, 0x93BA3759U },
   {     16, 0x9E3779B1U, 0xA94FC1E1U },
   {     16, 0x01234567U, 0x77126E47U },
   {     17, 0x00000000U, 0x89FDC23EU },
   {     17, 0x9E3779B1U, 0xC9910739U },
   {     17, 0x01234567U, 0x8CE2AF80U },
   {     31, 0x00000000U, 0x5F40E562U },
   {     31, 0x9E3779B1U, 0x5C0C3350U },
   {     31, 0x01234567U, 0x872FD58CU },
   {     32, 0x00000000U, 0xD89829ECU },
   {     32, 0x9E3779B1U, 0xA5C44467U },
   {     32, 0x01234567U, 0x903C4460U },
   {     33, 0x00000000U, 0x31A427E5U },
   {     33, 0x9E3779B1U, 0x0DE5B1F9U },
   {     33, 0x01234567U, 0xDE84B464U },
   {     63, 0x00000000U, 0xF1D48FDBU },
   {     63, 0x9E3779B1U, 0x956B3D77U },
   {     63, 0x01234567U, 0xD2C408BCU },
   {     64, 0x00000000U, 0x02E95DBBU },
   {     64, 0x9E3779B1U, 0xCF82F830U },
   {     64, 0x01234567U, 0x8AD71BFBU },
   {     65, 0x00000000U, 0x16992B3DU },
   {     65, 0x9E3779B1U, 0x428EEC5FU },
   {     65, 0x01234567U, 0x6F4DEBDAU },
   {    100, 0x00000000U, 0x96AD8143U },
   {    100, 0x9E3779B1U, 0x83D48124U },
   {    100, 0x01234567U, 0xDF1138F2U },
   {   1000, 0x00000000U, 0x2052D698U },
   {   1000, 0x9E3779B1U, 0xD38B6679U },
   {   1000, 0x01234567U, 0xF608BBCBU },
   {   4097, 0x00000000U, 0x4115D4E2U },
   {   4097, 0x9E3779B1U, 0xD0552AEDU },
   {   4097, 0x01234567U, 0x2D53CE1CU },
   { 100000, 0x00000000U, 0x7DA1E9AEU },
   { 100000, 0x9E3779B1U, 0xFAAE15DAU },
   { 100000, 0x01234567U, 0x0D3876E7U },
};

/* XSUM_XXH64_testdata */
static const vec_t xxh64_spec[] = {
   {   0,       0, 0xEF46DB3751D8E999ULL },
   {   0, PRIME32, 0xAC75FDA2929B17EFULL },
   {   1,       0, 0xE934A84ADB052768ULL },
   {   1, PRIME32, 0x5014607643A9B4C3ULL },
   {   4,       0, 0x9136A0DCA57457EEULL },
   {  14,       0, 0x8282DCC4994E35C8ULL },
   {  14, PRIME32, 0xC3BD6BF63DEB6DF0ULL },
   { 222,       0, 0xB641AE8CB691C174ULL },
   { 222, PRIME32, 0x20CB8AB7AE10C14AULL },
   {     31, 0x0000000000000000ULL, 0x299B39A290E6D783ULL },
   {     31, 0x9E3779B185EBCA8DULL, 0x51AAF1A336575F00ULL },
   {     31, 0x0123456789ABCDEFULL, 0x15DF0C5F454CB442ULL },
   {     32, 0x0000000000000000ULL, 0x18B216492BB44B70ULL },
   {     32, 0x9E3779B185EBCA8DULL, 0x21D817283F4B6283ULL },
   {     32, 0x0123456789ABCDEFULL, 0x82335D2BA9AFBF4EULL },
   {     33, 0x0000000000000000ULL, 0x55C8DC3E578F5B59ULL },
   {     33, 0x9E3779B185EBCA8DULL, 0xB09782549294DF85ULL },
   {     33, 0x0123456789ABCDEFULL, 0x28F7AA5CD4F51D46ULL },
   {     63, 0x0000000000000000ULL, 0xA9EFBE0FA0F3F4E7ULL },
   {     63, 0x9E3779B185EBCA8DULL, 0x34C3933DC0040446ULL },
   {     63, 0x0123456789ABCDEFULL, 0x9F2E7DD211D5FD08ULL },
   {     64, 0x0000000000000000ULL, 0xEF558F8ACAC2B5CDULL },
   {     64, 0x9E3779B185EBCA8DULL, 0xF90D26FED8023D61ULL },
   {     64, 0x0123456789ABCDEFULL, 0x9406ECC32D7852ECULL },
   {     65, 0x0000000000000000ULL, 0xDE0F20DC2631AF7AULL },
   {     65, 0x9E3779B185EBCA8DULL, 0x7814174CD6405BEEULL },
   {     65, 0x0123456789ABCDEFULL, 0x94E74DEC4157C995ULL },
   {    100, 0x0000000000000000ULL, 0x4BFE019CD91D9EA4ULL },
   {    100, 0x9E3779B185EBCA8DULL, 0x38F1D4AABFD12D0FULL },
   {    100, 0x0123456789ABCDEFULL, 0x70F40596D4A2F05BULL },
   {   1000, 0x0000000000000000ULL, 0x52BD1358F22E9EF7ULL },
   {   1000, 0x9E3779B185EBCA8DULL, 0x3FE6446814FAE5EDULL },
   {   1000, 0x0123456789ABCDEFULL, 0x6FEBFAD7085386E5ULL },
   {   4097, 0x0000000000000000ULL, 0xF617DE30F1C0ABB6ULL },
   {   4097, 0x9E3779B185EBCA8DULL, 0x7A4E1FBFDD1DDED1ULL },
   {   4097, 0x0123456789ABCDEFULL, 0x0EC301EA1B060486ULL },
   { 100000, 0x0000000000000000ULL, 0x2F2257F45994FF6AULL },
   { 100000, 0x9E3779B185EBCA8DULL, 0xA53C361A45679B06ULL },
   { 100000, 0x0123456789ABCDEFULL, 0x19A6D33D882D5112ULL },
};

/* XSUM_XXH3_testdata */
static const vec_t xxh3_spec[] = {
   {    0,       0, 0x2D06800538D394C2ULL },
   {    0, PRIME64, 0xA8A6B918B2F0364AULL },
   {    1,       0, 0xC44BDFF4074EECDBULL },
   {    1, PRIME64, 0x032BE332DD766EF8ULL },
   {    6,       0, 0x27B56A84CD2D7325ULL },
   {    6, PRIME64, 0x84589C116AB59AB9ULL },
   {   12,       0, 0xA713DAF0DFBB77E7ULL },
   {   12, PRIME64, 0xE7303E1B2336DE0EULL },
   {   24,       0, 0xA3FE70BF9D3510EBULL },
   {   24, PRIME64, 0x850E80FC35BDD690ULL },
   {   48,       0, 0x397DA259ECBA1F11ULL },
   {   48, PRIME64, 0xADC2CBAA44ACC616ULL },
   {   80,       0, 0xBCDEFBBB2C47C90AULL },
   {   80, PRIME64, 0xC6DD0CB699532E73ULL },
   {  195,       0, 0xCD94217EE362EC3AULL },
   {  195, PRIME64, 0xBA68003D370CB3D9ULL },
   {  403,       0, 0xCDEB804D65C6DEA4ULL },
   {  403, PRIME64, 0x6259F6ECFD6443FDULL },
   {  512,       0, 0x617E49599013CB6BULL },
   {  512, PRIME64, 0x3CE457DE14C27708ULL },
   { 2048,       0, 0xDD59E2C3A5F038E0ULL },
   { 2048, PRIME64, 0x66F81670669ABABCULL },
   { 2240,       0, 0x6E73A90539CF2948ULL },
   { 2240, PRIME64, 0x757BA8487D1B5247ULL },
   { 2367,       0, 0xCB37AEB9E5D361EDULL },
   { 2367, PRIME64, 0xD2DB3415B942B42AULL },
   {    129, 0x0000000000000000ULL, 0x98F1B0A679A2CA29ULL },
   {    129, 0x9E3779B185EBCA8DULL, 0x21FFFDBCA099C844ULL },
   {    129, 0x0123456789ABCDEFULL, 0x028E1AF162B1D2A9ULL },
   {    240, 0x0000000000000000ULL, 0x81C3C2B67F568CCFULL },
   {    240, 0x9E3779B185EBCA8DULL, 0xCC0F58C27EF3D8EEULL },
   {    240, 0x0123456789ABCDEFULL, 0xFF9A5EA1F3E336C1ULL },
   {    241, 0x0000000000000000ULL, 0xC5A639ECD2030E5EULL },
   {    241, 0x9E3779B185EBCA8DULL, 0xDDA9B0A161D4829AULL },
   {    241, 0x0123456789ABCDEFULL, 0x39D4913D191D5F3DULL },
   {    255, 0x0000000000000000ULL, 0xE98F979F4ED8A197ULL },
   {    255, 0x9E3779B185EBCA8DULL, 0x2ACA7901D9538C75ULL },
   {    255, 0x0123456789ABCDEFULL, 0x028E72AF5FFADEA6ULL },
   {    256, 0x0000000000000000ULL, 0x55DE574AD89D0AC5ULL },
   {    256, 0x9E3779B185EBCA8DULL, 0x4D30234B7A3AA61CULL },
   {    256, 0x0123456789ABCDEFULL, 0x1D48B7293297B67EULL },
   {   1023, 0x0000000000000000ULL, 0x87A8F7B2F2E22496ULL },
   {   1023, 0x9E3779B185EBCA8DULL, 0x0F0F02DE8590E1B5ULL },
   {   1023, 0x0123456789ABCDEFULL, 0x4AF7B4E4D28BE1B5ULL },
   {   1024, 0x0000000000000000ULL, 0xDD85C9B5C1109C5CULL },
   {   1024, 0x9E3779B185EBCA8DULL, 0xEF368A8A2EBABAEFULL },
   {   1024, 0x0123456789ABCDEFULL, 0x409D0F8806FD35EBULL },
   {   1025, 0x0000000000000000ULL, 0xD870C0FA13211C6AULL },
   {   1025, 0x9E3779B185EBCA8DULL, 0x96792BCF9AF88519ULL },
   {   1025, 0x0123456789ABCDEFULL, 0xB09ED51FDD614F0FULL },
   {   1088, 0x0000000000000000ULL, 0xCC1450EA6B52A8F4ULL },
   {   1088, 0x9E3779B185EBCA8DULL, 0x542632D046F3DDE4ULL },
   {   1088, 0x0123456789ABCDEFULL, 0x2B7F77D992CF45C0ULL },
   {   4103, 0x0000000000000000ULL, 0xD6E778C94923EA44ULL },
   {   4103, 0x9E3779B185EBCA8DULL, 0x917A70D1756179ADULL },
   {   4103, 0x0123456789ABCDEFULL, 0x7E60E72087D382EBULL },
   {  16384, 0x0000000000000000ULL, 0xEDD17B079A94769EULL },
   {  16384, 0x9E3779B185EBCA8DULL, 0x53DD5B3F9786A823ULL },
   {  16384, 0x0123456789ABCDEFULL, 0xA73A83F142BDF3C2ULL },
   { 100000, 0x0000000000000000ULL, 0x34D658192A014311ULL },
   { 100000, 0x9E3779B185EBCA8DULL, 0x0682260A8A5AFE82ULL },
   { 100000, 0x0123456789ABCDEFULL, 0xF39E05B863A8BB36ULL },
};

typedef uint64_t (*path_fn)(const uint8_t *in, size_t len, uint64_t seed);

typedef struct
{
   const char *name;
   path_fn     fn;
   int         id;   /* xxh3_path for it */
} path_t;

/* XXH3's 128-bit hash of the same buffer, from the reference: every
 * range of lengths, and either side of each, with and without a seed */
static const vec128_t xxh128_spec[] = {
   {      0U, 0, 0x6001C324468D497FULL, 0x99AA06D3014798D8ULL },
   {      0U, PRIME32, 0x5444F7869C671AB0ULL, 0x92220AE55E14AB50ULL },
   {      0U, PRIME64, 0xA986DFC5D7605BFEULL, 0x00FEAA732A3CE25EULL },
   {      1U, 0, 0xC44BDFF4074EECDBULL, 0xA6CD5E9392000F6AULL },
   {      1U, PRIME32, 0xB53D5557E7F76F8DULL, 0x89B99554BA22467CULL },
   {      2U, 0, 0x7A9978044CB8A8BBULL, 0x76750C3C7BF95668ULL },
   {      2U, PRIME32, 0x8295910C7638B180ULL, 0x8B75A791EC034873ULL },
   {      2U, PRIME64, 0x764B35C90519AD88ULL, 0x7B96E6A600DAE67DULL },
   {      3U, 0, 0x54247382A8D6B94DULL, 0x20EFC49FF02422EAULL },
   {      3U, PRIME32, 0xF173D14DAD53A5DCULL, 0x48F82C2FE0ABD468ULL },
   {      4U, 0, 0x2E7D8D6876A39FE9ULL, 0x970D585AC632BF8EULL },
   {      4U, PRIME32, 0xEF78D5C489CFE10BULL, 0x7170492A2AA08992ULL },
   {      4U, PRIME64, 0xBFAF51F1E67E0B0FULL, 0x3D53E5DFD837D927ULL },
   {      6U, 0, 0x3E7039BDDA43CFC6ULL, 0x082AFE0B8162D12AULL },
   {      6U, PRIME32, 0x269D8F70BE98856EULL, 0x5A865B5389ABD2B1ULL },
   {      8U, 0, 0x64C69CAB4BB21DC5ULL, 0x47A7F080D82BB456ULL },
   {      8U, PRIME32, 0x5F462F3DE2E8B940ULL, 0xF959013232655FF1ULL },
   {      8U, PRIME64, 0x7B29471DC729B5FFULL, 0xF50CEC145BCD5C5AULL },
   {      9U, 0, 0xED7CCBC501EB7501ULL, 0x564EF6078950D457ULL },
   {      9U, PRIME32, 0x07DE00B45EEE033AULL, 0x75FB6D1BD353B45CULL },
   {     12U, 0, 0x061A192713F69AD9ULL, 0x6E3EFD8FC7802B18ULL },
   {     12U, PRIME32, 0x9BE9F9A67F3C7DFBULL, 0xD7E09D518A3405D3ULL },
   {     12U, PRIME64, 0x5D92B5D7190B12D1ULL, 0xFF0D60ACD02ED401ULL },
   {     16U, 0, 0x562980258A998629ULL, 0xC68C368ECF8A9C05ULL },
   {     16U, PRIME32, 0xB07EEEAB4C56392BULL, 0x3767C90D0CDBB93DULL },
   {     17U, 0, 0xABBC12D11973D7DBULL, 0x955FA78643ED3669ULL },
   {     17U, PRIME32, 0x3CC9FF6CAE79ACCBULL, 0x99E7C628E75D6431ULL },
   {     17U, PRIME64, 0x980A14119985A7DFULL, 0xD77681219E464828ULL },
   {     24U, 0, 0x1E7044D28B1B901DULL, 0x0CE966E4678D3761ULL },
   {     24U, PRIME32, 0xD7304C54EBAD40A9ULL, 0x3162026714A6A243ULL },
   {     32U, 0, 0x278410A17595E3F9ULL, 0x98FC6458710DC2E8ULL },
   {     32U, PRIME32, 0x3589C5CD99CD6267ULL, 0x326D21E5BCD395DEULL },
   {     32U, PRIME64, 0x0054E82631CEF166ULL, 0xCC587E4FCDB86BC5ULL },
   {     33U, 0, 0xE593BC4E5914C9D1ULL, 0x3103C192CEAA2DEDULL },
   {     33U, PRIME32, 0x5A785FEC2AE2B28FULL, 0x1B9738AFBE6CBB38ULL },
   {     48U, 0, 0xF942219AED80F67BULL, 0xA002AC4E5478227EULL },
   {     48U, PRIME32, 0x7BA3C3E453A1934EULL, 0x163ADDE36C072295ULL },
   {     48U, PRIME64, 0x3A94D91333ED395AULL, 0xBC689F4C0152FB44ULL },
   {     64U, 0, 0xEFDB6A44690721A9ULL, 0x6D90E81A9B0FD622ULL },
   {     64U, PRIME32, 0x592B9762BBEBCEBBULL, 0x5F29E4EDBA49A7AEULL },
   {     65U, 0, 0xFE2F650FA500EC6EULL, 0x6C074D65E54DB85AULL },
   {     65U, PRIME32, 0xDB4D44A434CF6830ULL, 0xFD0EBD6E81275E11ULL },
   {     65U, PRIME64, 0x9D60C345E5C297CDULL, 0x72503A6FA8D07ADBULL },
   {     80U, 0, 0x454AE6BF7A8A532DULL, 0xFDF2CEFDE9EAAC8AULL },
   {     80U, PRIME32, 0x7ABFEBDF2326DFF0ULL, 0x27F9BE94EF318D63ULL },
   {     96U, 0, 0xE9324473EA9AFEBEULL, 0xD9D0B885F56C93F1ULL },
   {     96U, PRIME32, 0x4F7CE88D5FF06796ULL, 0x326705F7850BAF1AULL },
   {     96U, PRIME64, 0xD61F3AB58705C405ULL, 0x6F9ED3C2008CB388ULL },
   {     97U, 0, 0x7C87228AE9671BA7ULL, 0x09DFF37FAA6B284CULL },
   {     97U, PRIME32, 0x320C5A9B1F530A27ULL, 0x300800B50F2DB8D6ULL },
   {    128U, 0, 0xEBB15E34A7FB5AB1ULL, 0x39992220E045260AULL },
   {    128U, PRIME32, 0x1453819941D93C1DULL, 0x98801187DF8D614DULL },
   {    128U, PRIME64, 0x8394F5C51F1D8246ULL, 0xA0F7CCB68EE02ADDULL },
   {    129U, 0, 0x86C9E3BC8F0A3B5CULL, 0x03815FC91F1B30B6ULL },
   {    129U, PRIME32, 0xB37B716F66B40F02ULL, 0xB7F7349A47B39E56ULL },
   {    160U, 0, 0x737126C8D7C09CEEULL, 0xBA5D218964B622ADULL },
   {    160U, PRIME32, 0x1D704868FFB6EE1BULL, 0xA9BBBF6674F8D58BULL },
   {    160U, PRIME64, 0x46A4A3F67CCD556EULL, 0xC6B7ABC26DEF52ACULL },
   {    195U, 0, 0x3FB593C086A66075ULL, 0x7729543A26B207EEULL },
   {    195U, PRIME32, 0x6447716EBBD2DA99ULL, 0xC45384C328326617ULL },
   {    240U, 0, 0x5C9AAE94C8EBE5A0ULL, 0xAA4202DAA2769DC8ULL },
   {    240U, PRIME32, 0xCA19087F1D335DAEULL, 0xDA888104BEAE5AE0ULL },
   {    240U, PRIME64, 0x604E98DB085C1864ULL, 0x29D2133D6EA58C5BULL },
   {    241U, 0, 0xC5A639ECD2030E5EULL, 0x99A80ECF0ECFC647ULL },
   {    241U, PRIME32, 0x5927E3637BAC8149ULL, 0x4BF2229C3A8FC3C3ULL },
   {    255U, 0, 0xE98F979F4ED8A197ULL, 0x961375C87E09EFBCULL },
   {    255U, PRIME32, 0x437EA109CB7CE24DULL, 0xEE657E12607ADFFEULL },
   {    255U, PRIME64, 0x2ACA7901D9538C75ULL, 0xE72EC0137D62DF44ULL },
   {    256U, 0, 0x55DE574AD89D0AC5ULL, 0x8B1C66091423D288ULL },
   {    256U, PRIME32, 0x443D04D43F60C57FULL, 0xD540CC8620D8DD65ULL },
   {    403U, 0, 0xCDEB804D65C6DEA4ULL, 0x1B6DE21E332DD73DULL },
   {    403U, PRIME64, 0x6259F6ECFD6443FDULL, 0xBED311971E0BE8F2ULL },
   {    512U, 0, 0x617E49599013CB6BULL, 0x18D2D110DCC9BCA1ULL },
   {    512U, PRIME32, 0x545F610E9F5A78ECULL, 0x06EEB0D56508040FULL },
   {   1023U, 0, 0x87A8F7B2F2E22496ULL, 0xE8083E4D83214C3CULL },
   {   1023U, PRIME64, 0x0F0F02DE8590E1B5ULL, 0x96B80FE329CE5E35ULL },
   {   1024U, 0, 0xDD85C9B5C1109C5CULL, 0x0D30D24071C64C57ULL },
   {   1024U, PRIME32, 0xB8B95C07CD4A75FAULL, 0x885B0B4DEBE3D2FFULL },
   {   1025U, 0, 0xD870C0FA13211C6AULL, 0xFD3EE4FE7F2954C6ULL },
   {   1025U, PRIME64, 0x96792BCF9AF88519ULL, 0x2C383949F57BF7E1ULL },
   {   2048U, 0, 0xDD59E2C3A5F038E0ULL, 0xF736557FD47073A5ULL },
   {   2048U, PRIME32, 0x230D43F30206260BULL, 0x7FB03F7E7186C3EAULL },
   {   2099U, 0, 0xC6B9D9B3FC9AC765ULL, 0xAD48AE0A0951DC52ULL },
   {   2099U, PRIME64, 0x184F316843663974ULL, 0xEF4C13B1D2FDAD6EULL },
   {   2240U, 0, 0x6E73A90539CF2948ULL, 0xCCB134FBFA7CE49DULL },
   {   2240U, PRIME32, 0xED385111126FBA6FULL, 0x50A1FE17B338995FULL },
   {   4096U, 0, 0xE91206429D1F48F9ULL, 0xB9CFAEA2CA5626A4ULL },
   {   4096U, PRIME64, 0x2A3BBB20A5439DCDULL, 0x8FBC8FD4D526D1BDULL },
   {   8192U, 0, 0xD63690A28889A350ULL, 0x8A3F76FA124FDEFEULL },
   {   8192U, PRIME32, 0x0EB2A00E57693E78ULL, 0x562936B75928A875ULL },
   {  65536U, 0, 0x918F7F0F912CA480ULL, 0xDEAFBD9DF07EDB70ULL },
   {  65536U, PRIME64, 0xBCB1719DE7BEE55BULL, 0x1C6EF654C38C880DULL },
   {  99999U, 0, 0x5E6F27F3B624BC64ULL, 0xB1B13CAD27E10A2AULL },
   {  99999U, PRIME32, 0x88C85E6FB1193DE2ULL, 0x5C5B56303327D993ULL },
};

static unsigned failures;
static unsigned checks;

static uint64_t rng = 88172645463325252ULL;

static size_t next_rand(size_t below)
{
   rng ^= rng << 13;
   rng ^= rng >> 7;
   rng ^= rng << 17;
   return (size_t)(rng % below);
}

/* @len octets at @in through an xxh3_state_t in pieces: of @step each,
 * or, with @step 0, of random sizes up to two blocks */
static uint64_t xxh3_pieces(const uint8_t *in, size_t len, uint64_t seed,
      size_t step)
{
   static xxh3_state_t st;
   size_t at = 0;
   xxh3_reset(&st, seed);
   xxh3_update(&st, in, 0);
   while (at < len)
   {
      size_t k = step ? step : 1 + next_rand(2 * 1024 + 70);
      if (k > len - at)
         k = len - at;
      xxh3_update(&st, in + at, k);
      at += k;
   }
   return xxh3_digest(&st);
}

static void fail(const char *what, unsigned len, uint64_t seed,
      uint64_t got, uint64_t want)
{
   if (failures++ < 20)
      printf("[FAIL] %s, %u octets, seed %016llX: %016llX, not %016llX\n",
            what, len, (unsigned long long)seed, (unsigned long long)got,
            (unsigned long long)want);
}

int main(void)
{
   uint8_t *buf = (uint8_t*)malloc(BUF_LEN + 8);
   path_t   paths[5];
   unsigned np = 0, i, p;
   uint64_t g  = PRIME32;
   size_t   n;

   if (!buf)
      return 2;
   /* XSUM_fillTestBuffer */
   for (n = 0; n < BUF_LEN; n++)
   {
      buf[n] = (uint8_t)(g >> 56);
      g     *= PRIME64;
   }

   /* NEON builds no scalar path */
#if !defined(XXH3_HAVE_NEON)
   paths[np].name = "scalar";
   paths[np].id   = 1;
   paths[np++].fn = xxh3_long_scalar;
#endif
#if defined(XXH3_HAVE_SSE2)
   {
      uint64_t simd = cpu_features_get();
      if (simd & RETRO_SIMD_SSE2)
      {
         paths[np].name = "SSE2";
         paths[np].id   = 2;
         paths[np++].fn = xxh3_long_sse2;
      }
#if defined(XXH3_HAVE_AVX2)
      if (simd & RETRO_SIMD_AVX2)
      {
         paths[np].name = "AVX2";
         paths[np].id   = 3;
         paths[np++].fn = xxh3_long_avx2;
      }
#endif
#if defined(XXH3_HAVE_AVX512)
      if (simd & RETRO_SIMD_AVX512)
      {
         paths[np].name = "AVX-512";
         paths[np].id   = 4;
         paths[np++].fn = xxh3_long_avx512;
      }
#endif
   }
#elif defined(XXH3_HAVE_NEON)
   paths[np].name = "NEON";
   paths[np].id   = 0;
   paths[np++].fn = xxh3_long_neon;
#endif

   /* XXH32: whole, and in pieces */
   for (i = 0; i < sizeof(xxh32_spec) / sizeof(xxh32_spec[0]); i++)
   {
      const vec32_t *v = &xxh32_spec[i];
      uint32_t       h = xxh32(buf, v->len, v->seed);
      xxh32_state_t  s;
      size_t         at;
      checks++;
      if (h != v->hash)
         fail("xxh32", v->len, v->seed, h, v->hash);
      for (n = 1; n <= 37; n += 2)
      {
         xxh32_reset(&s, v->seed);
         xxh32_update(&s, buf, 0);
         for (at = 0; at < v->len; at += n)
            xxh32_update(&s, buf + at, at + n > v->len ? v->len - at : n);
         checks++;
         if ((h = xxh32_digest(&s)) != v->hash)
            fail("xxh32 in pieces", v->len, v->seed, h, v->hash);
      }
   }

   /* XXH64: whole, and in pieces */
   for (i = 0; i < sizeof(xxh64_spec) / sizeof(xxh64_spec[0]); i++)
   {
      const vec_t  *v = &xxh64_spec[i];
      uint64_t      h = xxh64(buf, v->len, v->seed);
      xxh64_state_t s;
      size_t        at;
      checks++;
      if (h != v->hash)
         fail("xxh64", v->len, v->seed, h, v->hash);
      for (n = 1; n <= 97; n += 3)
      {
         xxh64_reset(&s, v->seed);
         for (at = 0; at < v->len; at += n)
            xxh64_update(&s, buf + at, at + n > v->len ? v->len - at : n);
         checks++;
         if ((h = xxh64_digest(&s)) != v->hash)
            fail("xxh64 in pieces", v->len, v->seed, h, v->hash);
      }
   }

   /* XXH3 at every length to 128 the compiler knows, which xxh3.h
    * hashes in place, and just past it, against the function */
#define XXH3_KNOWN(n) do { \
   checks += 2; \
   if (xxh3_64(buf + 3, n, 0) != (xxh3_64)(buf + 3, n, 0)) \
      fail("xxh3_64 known length", n, 0, xxh3_64(buf + 3, n, 0), \
            (xxh3_64)(buf + 3, n, 0)); \
   if (xxh3_64(buf + 3, n, PRIME64) != (xxh3_64)(buf + 3, n, PRIME64)) \
      fail("xxh3_64 known length", n, PRIME64, \
            xxh3_64(buf + 3, n, PRIME64), (xxh3_64)(buf + 3, n, PRIME64)); \
} while (0)
   XXH3_KNOWN(0); XXH3_KNOWN(1); XXH3_KNOWN(2); XXH3_KNOWN(3); XXH3_KNOWN(4); XXH3_KNOWN(5); XXH3_KNOWN(6); XXH3_KNOWN(7);
   XXH3_KNOWN(8); XXH3_KNOWN(9); XXH3_KNOWN(10); XXH3_KNOWN(11); XXH3_KNOWN(12); XXH3_KNOWN(13); XXH3_KNOWN(14); XXH3_KNOWN(15);
   XXH3_KNOWN(16); XXH3_KNOWN(17); XXH3_KNOWN(18); XXH3_KNOWN(19); XXH3_KNOWN(20); XXH3_KNOWN(21); XXH3_KNOWN(22); XXH3_KNOWN(23);
   XXH3_KNOWN(24); XXH3_KNOWN(25); XXH3_KNOWN(26); XXH3_KNOWN(27); XXH3_KNOWN(28); XXH3_KNOWN(29); XXH3_KNOWN(30); XXH3_KNOWN(31);
   XXH3_KNOWN(32); XXH3_KNOWN(33); XXH3_KNOWN(34); XXH3_KNOWN(35); XXH3_KNOWN(36); XXH3_KNOWN(37); XXH3_KNOWN(38); XXH3_KNOWN(39);
   XXH3_KNOWN(40); XXH3_KNOWN(41); XXH3_KNOWN(42); XXH3_KNOWN(43); XXH3_KNOWN(44); XXH3_KNOWN(45); XXH3_KNOWN(46); XXH3_KNOWN(47);
   XXH3_KNOWN(48); XXH3_KNOWN(49); XXH3_KNOWN(50); XXH3_KNOWN(51); XXH3_KNOWN(52); XXH3_KNOWN(53); XXH3_KNOWN(54); XXH3_KNOWN(55);
   XXH3_KNOWN(56); XXH3_KNOWN(57); XXH3_KNOWN(58); XXH3_KNOWN(59); XXH3_KNOWN(60); XXH3_KNOWN(61); XXH3_KNOWN(62); XXH3_KNOWN(63);
   XXH3_KNOWN(64); XXH3_KNOWN(65); XXH3_KNOWN(66); XXH3_KNOWN(67); XXH3_KNOWN(68); XXH3_KNOWN(69); XXH3_KNOWN(70); XXH3_KNOWN(71);
   XXH3_KNOWN(72); XXH3_KNOWN(73); XXH3_KNOWN(74); XXH3_KNOWN(75); XXH3_KNOWN(76); XXH3_KNOWN(77); XXH3_KNOWN(78); XXH3_KNOWN(79);
   XXH3_KNOWN(80); XXH3_KNOWN(81); XXH3_KNOWN(82); XXH3_KNOWN(83); XXH3_KNOWN(84); XXH3_KNOWN(85); XXH3_KNOWN(86); XXH3_KNOWN(87);
   XXH3_KNOWN(88); XXH3_KNOWN(89); XXH3_KNOWN(90); XXH3_KNOWN(91); XXH3_KNOWN(92); XXH3_KNOWN(93); XXH3_KNOWN(94); XXH3_KNOWN(95);
   XXH3_KNOWN(96); XXH3_KNOWN(97); XXH3_KNOWN(98); XXH3_KNOWN(99); XXH3_KNOWN(100); XXH3_KNOWN(101); XXH3_KNOWN(102); XXH3_KNOWN(103);
   XXH3_KNOWN(104); XXH3_KNOWN(105); XXH3_KNOWN(106); XXH3_KNOWN(107); XXH3_KNOWN(108); XXH3_KNOWN(109); XXH3_KNOWN(110); XXH3_KNOWN(111);
   XXH3_KNOWN(112); XXH3_KNOWN(113); XXH3_KNOWN(114); XXH3_KNOWN(115); XXH3_KNOWN(116); XXH3_KNOWN(117); XXH3_KNOWN(118); XXH3_KNOWN(119);
   XXH3_KNOWN(120); XXH3_KNOWN(121); XXH3_KNOWN(122); XXH3_KNOWN(123); XXH3_KNOWN(124); XXH3_KNOWN(125); XXH3_KNOWN(126); XXH3_KNOWN(127);
   XXH3_KNOWN(128); XXH3_KNOWN(129); XXH3_KNOWN(130); XXH3_KNOWN(240);
#undef XXH3_KNOWN

   /* XXH3: the chosen path, then each */
   for (i = 0; i < sizeof(xxh3_spec) / sizeof(xxh3_spec[0]); i++)
   {
      const vec_t *v = &xxh3_spec[i];
      uint64_t     h = xxh3_64(buf, v->len, v->seed);
      checks++;
      if (h != v->hash)
         fail("xxh3_64", v->len, v->seed, h, v->hash);
      if (v->len <= 240)
         continue;
      for (p = 0; p < np; p++)
      {
         checks++;
         if ((h = paths[p].fn(buf, v->len, v->seed)) != v->hash)
            fail(paths[p].name, v->len, v->seed, h, v->hash);
      }
   }

   /* every length to three blocks, at every alignment, every path as
    * the first */
   for (n = 241; n <= 3 * 1024 + 64; n++)
   {
      unsigned off  = (unsigned)(n & 7);
      uint64_t seed = (n & 1) ? 0 : (uint64_t)n * PRIME64;
      uint64_t want = paths[0].fn(buf + off, n, seed);
      for (p = 1; p < np; p++)
      {
         uint64_t h = paths[p].fn(buf + off, n, seed);
         checks++;
         if (h != want)
            fail(paths[p].name, (unsigned)n, seed, h, want);
      }
   }

   /* XXH3 in pieces, through each path's blocks */
   for (p = 0; p < np; p++)
   {
      static const size_t steps[] = { 1, 7, 63, 64, 65, 100, 240, 241,
         255, 256, 257, 1000, 1023, 1024, 1025, 3000, 0 };
      static const size_t after[] = { 7, 63, 64, 65, 255, 256, 257, 300,
         1000 };
      unsigned lead;
#if defined(XXH3_HAVE_SSE2)
      retro_atomic_store_release_int(&xxh3_path, paths[p].id);
#endif
      for (i = 0; i < sizeof(xxh3_spec) / sizeof(xxh3_spec[0]); i++)
      {
         const vec_t *v = &xxh3_spec[i];
         unsigned     k;
         for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++)
         {
            uint64_t h = xxh3_pieces(buf, v->len, v->seed, steps[k]);
            checks++;
            if (h != v->hash)
               fail("xxh3 in pieces", v->len, v->seed, h, v->hash);
         }
      }
      /* held octets ending at every place in a stripe, then pieces that
       * are held after them, fill the stripe or go where they lie, and
       * leave every count of octets over */
      for (lead = 1; lead <= 64; lead++)
         for (i = 0; i < sizeof(after) / sizeof(after[0]); i++)
         {
            static xxh3_state_t st;
            uint64_t seed = (lead & 1) ? 0 : (uint64_t)lead * PRIME64;
            size_t   len  = 5000 + lead, at, k;
            uint64_t want = xxh3_64(buf, len, seed), h;
            xxh3_reset(&st, seed);
            xxh3_update(&st, buf, lead);
            for (at = lead; at < len; at += k)
            {
               k = after[i] < len - at ? after[i] : len - at;
               xxh3_update(&st, buf + at, k);
            }
            checks++;
            if ((h = xxh3_digest(&st)) != want)
               fail("xxh3 after a held lead", (unsigned)len, seed, h, want);
         }
      for (n = 0; n <= 3 * 1024 + 64; n++)
      {
         uint64_t seed = (n & 1) ? 0 : (uint64_t)n * PRIME64;
         uint64_t want = xxh3_64(buf + (n & 7), n, seed);
         uint64_t h    = xxh3_pieces(buf + (n & 7), n, seed, 0);
         checks++;
         if (h != want)
            fail("xxh3 split anywhere", (unsigned)n, seed, h, want);
      }      /* xxh3_64_pair: two spans hashed as the one they make, split
       * on a stripe (the direct path) and anywhere (the incremental
       * one), over the lengths either side of 240 and of a block */
      {
         static const size_t lens[] = { 0, 1, 16, 17, 128, 129, 240, 241,
            300, 1024, 1087, 1088, 2048, 3000, 4100 };
         for (i = 0; i < sizeof(lens) / sizeof(lens[0]); i++)
         {
            size_t   len = lens[i], cut;
            uint64_t seed = (i & 1) ? (uint64_t)len * PRIME64 : 0;
            uint64_t want = xxh3_64(buf + 3, len, seed);
            for (cut = 0; cut <= len; cut += (len < 300 ? 1 : 61))
            {
               uint64_t h = xxh3_64_pair(cut ? buf + 3 : NULL, cut,
                     len - cut ? buf + 3 + cut : NULL, len - cut, seed);
               checks++;
               if (h != want)
                  fail("xxh3_64_pair", (unsigned)cut, seed, h, want);
            }
            for (cut = 0; cut <= len; cut += 64)
            {
               uint64_t h = xxh3_64_pair(cut ? buf + 3 : NULL, cut,
                     len - cut ? buf + 3 + cut : NULL, len - cut, seed);
               checks++;
               if (h != want)
                  fail("xxh3_64_pair on a stripe", (unsigned)cut, seed, h, want);
            }
         }
      }

      /* xxh3_128: at once, and through a state in pieces, which is
       * where the long form takes this path's stripes */
      for (i = 0; i < sizeof(xxh128_spec) / sizeof(xxh128_spec[0]); i++)
      {
         static xxh3_state_t st;
         const vec128_t     *v = &xxh128_spec[i];
         uint64_t            lo, hi;
         size_t              at = 0, step = 1 + v->len % 301;

         xxh3_128(buf, v->len, v->seed, &lo, &hi);
         checks++;
         if (lo != v->lo || hi != v->hi)
            fail("xxh3_128", v->len, v->seed, lo ^ hi, v->lo ^ v->hi);

         xxh3_reset(&st, v->seed);
         while (at < v->len)
         {
            size_t k = v->len - at < step ? v->len - at : step;
            xxh3_update(&st, buf + at, k);
            at  += k;
            step = step * 3 + 1;
            if (step > 5000)
               step = 7;
         }
         xxh3_digest128(&st, &lo, &hi);
         checks++;
         if (lo != v->lo || hi != v->hi)
            fail("xxh3_128 in pieces", v->len, v->seed, lo ^ hi,
                  v->lo ^ v->hi);
      }
   }

   free(buf);
   printf("xxhash_test: XXH3 through");
   for (p = 0; p < np; p++)
      printf(" %s", paths[p].name);
   printf("; %u checks, %u failed\n", checks, failures);
   return failures ? 1 : 0;
}
