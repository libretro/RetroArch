/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (image_cms.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/* Matrix/TRC colour management to sRGB.  Floating point builds the
 * tables, once per image; pixels go through integer tables only:
 * code -> linear light (Q14) per channel, a Q13 3x3 matrix, linear
 * light -> sRGB code.  Without a matrix the three steps fold into one
 * code -> code table per channel. */

/*
 * What it implements: matrix/TRC ICC colour transforms and image
 * colour-space conversion helpers.
 *
 * What it does not implement: general ICC LUT-profile processing or
 * image-file parsing.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <retro_environment.h>
#include <retro_inline.h>
#include <retro_endianness.h>
#include <formats/image_cms.h>

/* The matrix four pixels at a time; the tables stay scalar (no
 * gathers), and every step gives the scalar result to the bit */
#if defined(__SSE2__)
#include <emmintrin.h>
#define CMS_SSE2 1
#elif (defined(__ARM_NEON) || defined(__ARM_NEON__)) \
      && !defined(VITA) && !defined(WEBOS) && !defined(HAVE_LIBNX)
#include <arm_neon.h>
#define CMS_NEON 1
#endif

#define CMS_LIN_BITS 14
#define CMS_LIN_ONE  (1 << CMS_LIN_BITS)
#define CMS_M_BITS   13

struct image_cms
{
   int32_t  m[9];                   /* Q13, row-major */
   int16_t  m16[9];                 /* the same, as the SIMD takes it */
   uint16_t in[3][256];             /* code -> linear Q14 */
   uint8_t  out[CMS_LIN_ONE + 1];   /* linear Q14 -> sRGB code */
   uint8_t  direct[3][256];         /* code -> code, without a matrix */
   uint16_t *in10;                  /* [3][1024], IMAGE_CMS_10BIT */
   uint16_t *out10;                 /* [CMS_LIN_ONE + 1] */
   bool     matrix;
};

/* sRGB in linear light: each 8-bit code, and the light at which the
 * code rounds up to the next (code + 0.5), so code <-> light takes a
 * lookup, not a power, and an sRGB file costs nothing to recognise */
static const double cms_srgb_lin[256] = {
   0.00000000000000000e+00, 3.03526983548837515e-04, 6.07053967097675030e-04,
   9.10580950646512491e-04, 1.21410793419535006e-03, 1.51763491774418741e-03,
   1.82116190129302498e-03, 2.12468888484186255e-03, 2.42821586839070012e-03,
   2.73174285193953726e-03, 3.03526983548837483e-03, 3.34653576389915865e-03,
   3.67650732404743502e-03, 4.02471701849630402e-03, 4.39144203741029249e-03,
   4.77695348069372746e-03, 5.18151670233838509e-03, 5.60539162420272113e-03,
   6.04883302285705218e-03, 6.51209079259447172e-03, 6.99541018726538514e-03,
   7.49903204322617013e-03, 8.02319298538499252e-03, 8.56812561806930169e-03,
   9.13405870222078545e-03, 9.72121732023784393e-03, 1.03298230296269365e-02,
   1.09600940064882406e-02, 1.16122451797438814e-02, 1.22864883569158666e-02,
   1.29830323421730072e-02, 1.37020830472896829e-02, 1.44438435960925413e-02,
   1.52085144229127060e-02, 1.59962933655096277e-02, 1.68073757528873768e-02,
   1.76419544883840776e-02, 1.85002201283796901e-02, 1.93823609569357229e-02,
   2.02885630566523902e-02, 2.12190103760035546e-02, 2.21738847933873745e-02,
   2.31533661781104030e-02, 2.41576324485047490e-02, 2.51868596273616234e-02,
   2.62412218948498907e-02, 2.73208916390748902e-02, 2.84260395044207866e-02,
   2.95568344378087967e-02, 3.07134437329936207e-02, 3.18960330730115177e-02,
   3.31047665708850483e-02, 3.43398068086821634e-02, 3.56013148750203220e-02,
   3.68894504011000185e-02, 3.82043715953464813e-02, 3.95462352767328301e-02,
   4.09151969068531698e-02, 4.23114106208096544e-02, 4.37350292569734511e-02,
   4.51862043856755408e-02, 4.66650863368800808e-02, 4.81718242268894051e-02,
   4.97065659841272184e-02, 5.12694583740432239e-02, 5.28606470231802530e-02,
   5.44802764424423547e-02, 5.61284900496000771e-02, 5.78054301910672086e-02,
   5.95112381629811851e-02, 6.12460542316175943e-02, 6.30100176531676603e-02,
   6.48032666929057588e-02, 6.66259386437728779e-02, 6.84781698444001524e-02,
   7.03600956965958757e-02, 7.22718506823174789e-02, 7.42135683801496138e-02,
   7.61853814813078095e-02, 7.81874218051863273e-02, 8.02198203144683097e-02,
   8.22827071298147944e-02, 8.43762115441487742e-02, 8.65004620365497356e-02,
   8.86555862857729415e-02, 9.08417111834076835e-02, 9.30589628466874236e-02,
   9.53074666309646629e-02, 9.75873471418624155e-02, 9.98987282471138910e-02,
   1.02241733088101278e-01, 1.04616484091104162e-01, 1.07023102978267587e-01,
   1.09461710778299331e-01, 1.11932427836905574e-01, 1.14435373826973719e-01,
   1.16970667758510810e-01, 1.19538427988345602e-01, 1.22138772229601844e-01,
   1.24771817560950460e-01, 1.27437680435647432e-01, 1.30136476690364267e-01,
   1.32868321553817920e-01, 1.35633329655205637e-01, 1.38431615032451827e-01,
   1.41263291140271641e-01, 1.44128470858057717e-01, 1.47027266497594983e-01,
   1.49959789810608535e-01, 1.52926151996150145e-01, 1.55926463707827340e-01,
   1.58960835060880351e-01, 1.62029375639110990e-01, 1.65132194501667606e-01,
   1.68269400189690693e-01, 1.71441100732822538e-01, 1.74647403655584982e-01,
   1.77888415983629117e-01, 1.81164244249860135e-01, 1.84474994500440886e-01,
   1.87820772300677785e-01, 1.91201682740791357e-01, 1.94617830441575712e-01,
   1.98069319559948803e-01, 2.01556253794397067e-01, 2.05078736390316901e-01,
   2.08636870145255671e-01, 2.12230757414055088e-01, 2.15860500113899151e-01,
   2.19526199729269178e-01, 2.23227957316808417e-01, 2.26965873510098337e-01,
   2.30740048524348956e-01, 2.34550582161005078e-01, 2.38397573812270946e-01,
   2.42281122465554721e-01, 2.46201326707835400e-01, 2.50158284729953273e-01,
   2.54152094330826694e-01, 2.58182852921595762e-01, 2.62250657529696007e-01,
   2.66355604802862300e-01, 2.70497791013065758e-01, 2.74677312060384538e-01,
   2.78894263476810345e-01, 2.83148740429991941e-01, 2.87440837726917420e-01,
   2.91770649817535865e-01, 2.96138270798320946e-01, 3.00543794415776389e-01,
   3.04987314069886106e-01, 3.09468922817508429e-01, 3.13988713375717488e-01,
   3.18546778125091745e-01, 3.23143209112950691e-01, 3.27778098056542067e-01,
   3.32451536346179188e-01, 3.37163615048330256e-01, 3.41914424908660752e-01,
   3.46704056355029488e-01, 3.51532599500439191e-01, 3.56400144145943398e-01,
   3.61306779783509446e-01, 3.66252595598839381e-01, 3.71237680474148957e-01,
   3.76262122990906223e-01, 3.81326011432529977e-01, 3.86429433787048915e-01,
   3.91572477749723091e-01, 3.96755230725626795e-01, 4.01977779832195625e-01,
   4.07240211901736648e-01, 4.12542613483903586e-01, 4.17885070848137252e-01,
   4.23267669986071515e-01, 4.28690496613906569e-01, 4.34153636174748780e-01,
   4.39657173840918736e-01, 4.45201194516227750e-01, 4.50785782838223348e-01,
   4.56411023180404496e-01, 4.62076999654406850e-01, 4.67783796112158812e-01,
   4.73531496148009323e-01, 4.79320183100826636e-01, 4.85149940056070372e-01,
   4.91020849847835450e-01, 4.96932995060870353e-01, 5.02886458032568373e-01,
   5.08881320854933539e-01, 5.14917665376521283e-01, 5.20995573204354079e-01,
   5.27115125705812981e-01, 5.33276404010505023e-01, 5.39479489012106961e-01,
   5.45724461370186598e-01, 5.52011401511999900e-01, 5.58340389634267686e-01,
   5.64711505704928896e-01, 5.71124829464872863e-01, 5.77580440429650510e-01,
   5.84078417891163992e-01, 5.90618840919336807e-01, 5.97201788363763142e-01,
   6.03827338855337459e-01, 6.10495570807864651e-01, 6.17206562419650884e-01,
   6.23960391675075887e-01, 6.30757136346146718e-01, 6.37596873994032420e-01,
   6.44479681970582030e-01, 6.51405637419823935e-01, 6.58374817279448243e-01,
   6.65387298282271944e-01, 6.72443156957687305e-01, 6.79542469633093726e-01,
   6.86685312435313167e-01, 6.93871761291989797e-01, 7.01101891932973120e-01,
   7.08375779891686652e-01, 7.15693500506480507e-01, 7.23055128921968882e-01,
   7.30460740090353333e-01, 7.37910408772730730e-01, 7.45404209540387219e-01,
   7.52942216776077755e-01, 7.60524504675292201e-01, 7.68151147247506882e-01,
   7.75822218317423373e-01, 7.83537791526193184e-01, 7.91297940332630012e-01,
   7.99102738014408676e-01, 8.06952257669251383e-01, 8.14846572216101128e-01,
   8.22785754396283320e-01, 8.30769876774654525e-01, 8.38799011740739897e-01,
   8.46873231509857716e-01, 8.54992608124233611e-01, 8.63157213454102012e-01,
   8.71367119198797058e-01, 8.79622396887831726e-01, 8.87923117881966428e-01,
   8.96269353374266609e-01, 9.04661174391149125e-01, 9.13098651793418870e-01,
   9.21581856277294498e-01, 9.30110858375423399e-01, 9.38685728457887780e-01,
   9.47306536733199644e-01, 9.55973353249286006e-01, 9.64686247894465110e-01,
   9.73445290398412322e-01, 9.82250550333117034e-01, 9.91102097113829683e-01,
   1.00000000000000000e+00,
};

static const double cms_srgb_mid[255] = {
   1.51763491774418758e-04, 4.55290475323256246e-04, 7.58817458872093707e-04,
   1.06234444242093128e-03, 1.36587142596976863e-03, 1.66939840951860620e-03,
   1.97292539306744355e-03, 2.27645237661628112e-03, 2.57997936016511869e-03,
   2.88350634371395626e-03, 3.18830090443053072e-03, 3.50925934958122880e-03,
   3.84831493309642546e-03, 4.20574803010494592e-03, 4.58183274052837829e-03,
   4.97683725027402157e-03, 5.39102415980637767e-03, 5.82465078404089624e-03,
   6.27796942691410433e-03, 6.75122763349862189e-03, 7.24466842212891701e-03,
   7.75853049866785920e-03, 8.29304845476232406e-03, 8.84845295169849749e-03,
   9.42497089126608650e-03, 1.00228255748690334e-02, 1.06422368519735727e-02,
   1.12834212588582943e-02, 1.19465921485221258e-02, 1.26319598125118598e-02,
   1.33397315953490310e-02, 1.40701120021644657e-02, 1.48233028000864121e-02,
   1.55995031138732691e-02, 1.63989095162336736e-02, 1.72217161132341007e-02,
   1.80681146251563778e-02, 1.89382944631340672e-02, 1.98324428018668529e-02,
   2.07507446486855027e-02, 2.16933829092162342e-02, 2.26605384498720572e-02,
   2.36523901573794972e-02, 2.46691149955319995e-02, 2.57108880593457587e-02,
   2.67778826267797802e-02, 2.78702702081692552e-02, 2.89882205935099689e-02,
   3.01319018977209037e-02, 3.13014806040028612e-02, 3.24971216054022113e-02,
   3.37189882446810724e-02, 3.49672423525879406e-02, 3.62420442846163732e-02,
   3.75435529563330969e-02, 3.88719258773515680e-02, 4.02273191840218300e-02,
   4.16098876709028731e-02, 4.30197848210793973e-02, 4.44571628353809117e-02,
   4.59221726605574462e-02, 4.74149640164627934e-02, 4.89356854222929710e-02,
   5.04844842219248705e-02, 5.20615066083971942e-02, 5.36668976475733681e-02,
   5.53008013010238345e-02, 5.69633604481629419e-02, 5.86547169076735431e-02,
   6.03750114582508116e-02, 6.21243838586947178e-02, 6.39029728673792125e-02,
   6.57109162611246023e-02, 6.75483508534980431e-02, 6.94154125125660826e-02,
   7.13122361781214076e-02, 7.32389558784054262e-02, 7.51957047463466671e-02,
   7.71826150353343149e-02, 7.91998181345450053e-02, 8.12474445838403808e-02,
   8.33256240882516430e-02, 8.54344855320670060e-02, 8.75741569925368030e-02,
   8.97447657532106091e-02, 9.19464383169197597e-02, 9.41793004184183769e-02,
   9.64434770366950217e-02, 9.87390924069669190e-02, 1.01066270032367789e-01,
   1.03425132695340219e-01, 1.05815802468742684e-01, 1.08238400726680978e-01,
   1.10693048155073623e-01, 1.13179864761960042e-01, 1.15698969887560094e-01,
   1.18250482214093414e-01, 1.20834519775366064e-01, 1.23451199966132422e-01,
   1.26100639551239319e-01, 1.28782954674559413e-01, 1.31498260867720485e-01,
   1.34246673058637161e-01, 1.37028305579851045e-01, 1.39843272176685102e-01,
   1.42691686015218283e-01, 1.45573659690085566e-01, 1.48489305232108681e-01,
   1.51438734115762696e-01, 1.54422057266483226e-01, 1.57439385067818877e-01,
   1.60490827368433675e-01, 1.63576493488963387e-01, 1.66696492228730342e-01,
   1.69850931872320504e-01, 1.73039920196026847e-01, 1.76263564474162499e-01,
   1.79521971485247595e-01, 1.82815247518073237e-01, 1.86143498377645572e-01,
   1.89506829391013737e-01, 1.92905345412984541e-01, 1.96339150831726872e-01,
   1.99808349574268879e-01, 2.03313045111890606e-01, 2.06853340465415009e-01,
   2.10429338210399719e-01, 2.14041140482232439e-01, 2.17688848981132166e-01,
   2.21372564977058678e-01, 2.25092389314532737e-01, 2.28848422417369052e-01,
   2.32640764293324448e-01, 2.36469514538662912e-01, 2.40334772342640002e-01,
   2.44236636491908216e-01, 2.48175205374845526e-01, 2.52150576985808839e-01,
   2.56162848929313736e-01, 2.60212118424143324e-01, 2.64298482307386451e-01,
   2.68422037038408168e-01, 2.72582878702753384e-01, 2.76781103015985130e-01,
   2.81016805327459651e-01, 2.85290080624038822e-01, 2.89601023533742230e-01,
   2.93949728329339355e-01, 2.98336288931884352e-01, 3.02760798914193219e-01,
   3.07223351504266107e-01, 3.11724039588655022e-01, 3.16262955715778338e-01,
   3.20840192099183574e-01, 3.25455840620759163e-01, 3.30109992833896415e-01,
   3.34802739966602869e-01, 3.39534172924568112e-01, 3.44304382294182532e-01,
   3.49113458345510830e-01, 3.53961491035220621e-01, 3.58848570009467016e-01,
   3.63774784606734791e-01, 3.68740223860637983e-01, 3.73744976502678794e-01,
   3.78789130964965692e-01, 3.83872775382892495e-01, 3.88995997597778254e-01,
   3.94158885159469563e-01, 3.99361525328905342e-01, 4.04604005080645313e-01,
   4.09886411105362669e-01, 4.15208829812301838e-01, 4.20571347331701373e-01,
   4.25974049517183873e-01, 4.31417021948112045e-01, 4.36900349931912846e-01,
   4.42424118506369646e-01, 4.47988412441883144e-01, 4.53593316243701528e-01,
   4.59238914154120659e-01, 4.64925290154655002e-01, 4.70652527968179080e-01,
   4.76420711061040725e-01, 4.82229922645146691e-01, 4.88080245680020341e-01,
   4.93971762874832909e-01, 4.99904556690407786e-01, 5.05878709341199606e-01,
   5.11894302797247014e-01, 5.17951418786101181e-01, 5.24050138794728726e-01,
   5.30190544071391878e-01, 5.36372715627503549e-01, 5.42596734239459644e-01,
   5.48862680450448948e-01, 5.55170634572239141e-01, 5.61520676686942166e-01,
   5.67912886648757165e-01, 5.74347344085691547e-01, 5.80824128401261852e-01,
   5.87343318776173517e-01, 5.93904994169980549e-01, 6.00509233322724767e-01,
   6.07156114756555620e-01, 6.13845716777331019e-01, 6.20578117476198732e-01,
   6.27353394731158920e-01, 6.34171626208608896e-01, 6.41032889364869130e-01,
   6.47937261447692037e-01, 6.54884819497752568e-01, 6.61875640350122252e-01,
   6.68909800635725582e-01, 6.75987376782780647e-01, 6.83108445018222099e-01,
   6.90273081369109032e-01, 6.97481361664016308e-01, 7.04733361534410463e-01,
   7.12029156416010056e-01, 7.19368821550131043e-01, 7.26752431985016822e-01,
   7.34180062577153958e-01, 7.41651787992573142e-01, 7.49167682708135829e-01,
   7.56727821012807111e-01, 7.64332277008914485e-01, 7.71981124613392744e-01,
   7.79674437559016331e-01, 7.87412289395617027e-01, 7.95194753491290207e-01,
   8.03021903033586670e-01, 8.10893811030693135e-01, 8.18810550312599528e-01,
   8.26772193532253952e-01, 8.34778813166705658e-01, 8.42830481518236696e-01,
   8.50927270715480466e-01, 8.59069252714530052e-01, 8.67256499300034012e-01,
   8.75489082086281734e-01, 8.83767072518276908e-01, 8.92090541872801124e-01,
   9.00459561259465247e-01, 9.08874201621751365e-01, 9.17334533738043634e-01,
   9.25840628222648676e-01, 9.34392555526806445e-01, 9.42990385939690090e-01,
   9.51634189589396606e-01, 9.60324036443927276e-01, 9.69059996312158778e-01,
   9.77842138844804309e-01, 9.86670533535366157e-01, 9.95545249721077496e-01,
};

/* The sRGB code light @l rounds to */
static unsigned cms_code(double l)
{
   unsigned lo = 0, hi = 255;
   while (lo < hi)
   {
      unsigned m = (lo + hi) >> 1;
      if (cms_srgb_mid[m] <= l)
         lo = m + 1;
      else
         hi = m;
   }
   return lo;
}

/* ---- arithmetic for the tables, without libm ---------------------- */

static double cms_ln(double x)
{
   /* x = m * 2^k, m in [1,2); ln m = 2 atanh((m - 1) / (m + 1)) */
   static const double ln2 = 0.69314718055994530942;
   double z, z2, term, sum;
   int    k = 0, i;
   if (x <= 0.0)
      return -1e300;
   while (x >= 2.0)
   {
      x *= 0.5;
      k++;
   }
   while (x < 1.0)
   {
      x *= 2.0;
      k--;
   }
   z    = (x - 1.0) / (x + 1.0);
   z2   = z * z;
   term = z;
   sum  = 0.0;
   for (i = 1; i < 60; i += 2)
   {
      double t = term / i;
      sum  += t;
      if (t < 1e-18 && t > -1e-18)
         break;
      term *= z2;
   }
   return 2.0 * sum + k * ln2;
}

static double cms_exp(double y)
{
   static const double ln2 = 0.69314718055994530942;
   double r, term, sum;
   int    k, i;
   if (y < -700.0)
      return 0.0;
   if (y > 700.0)
      y = 700.0;
   k    = (int)(y / ln2);
   r    = y - k * ln2;
   term = 1.0;
   sum  = 1.0;
   for (i = 1; i < 30; i++)
   {
      term *= r / i;
      sum  += term;
      if (term < 1e-18 && term > -1e-18)
         break;
   }
   for (; k > 0; k--)
      sum *= 2.0;
   for (; k < 0; k++)
      sum *= 0.5;
   return sum;
}

static double cms_pow(double x, double y)
{
   if (x <= 0.0)
      return 0.0;
   if (y == 1.0)
      return x;
   return cms_exp(y * cms_ln(x));
}

static double cms_srgb_decode(double v)
{
   return (v <= 0.04045) ? v / 12.92 : cms_pow((v + 0.055) / 1.055, 2.4);
}

static double cms_srgb_encode(double l)
{
   if (l <= 0.0)
      return 0.0;
   if (l >= 1.0)
      return 1.0;
   return (l <= 0.0031308) ? l * 12.92
                           : 1.055 * cms_pow(l, 1.0 / 2.4) - 0.055;
}

static double cms_curve_eval(const struct image_cms_curve *c, double x)
{
   double y;
   switch (c->type)
   {
      case IMAGE_CMS_CURVE_PARA:
         if (x >= c->p[4])
         {
            double t = c->p[1] * x + c->p[2];
            y = (t > 0.0 ? cms_pow(t, c->p[0]) : 0.0) + c->p[5];
         }
         else
            y = c->p[3] * x + c->p[6];
         break;
      case IMAGE_CMS_CURVE_TABLE:
         {
            double   pos = x * (double)(c->n - 1);
            unsigned i   = (unsigned)pos;
            double   f, a, b;
            if (i >= c->n - 1)
               i = c->n - 2;
            f = pos - i;
            a = (double)((c->table[2 * i] << 8) | c->table[2 * i + 1]);
            b = (double)((c->table[2 * i + 2] << 8)
                  | c->table[2 * i + 3]);
            y = (a + (b - a) * f) / 65535.0;
         }
         break;
      default:
         y = cms_srgb_decode(x);
         break;
   }
   if (y < 0.0)
      y = 0.0;
   if (y > 1.0)
      y = 1.0;
   return y;
}

/* A curve at 8-bit code @v */
static double cms_curve_code(const struct image_cms_curve *c, unsigned v)
{
   if (c->type == IMAGE_CMS_CURVE_SRGB)
      return cms_srgb_lin[v];
   return cms_curve_eval(c, v / 255.0);
}

/* Two curves that give the same light: one tag, or two copies of it */
static bool cms_curve_same(const struct image_cms_curve *a,
      const struct image_cms_curve *b)
{
   int i;
   if (a->type != b->type)
      return false;
   if (a->type == IMAGE_CMS_CURVE_TABLE)
      return    a->n == b->n
             && (a->table == b->table
                || !memcmp(a->table, b->table, (size_t)a->n * 2));
   for (i = 0; i < 7; i++)
      if (a->p[i] != b->p[i])
         return false;
   return true;
}

/* A parametric curve with sRGB's parameters, as v4 sRGB profiles give
 * it, read as sRGB's own */
static void cms_curve_srgb(struct image_cms_curve *c)
{
   static const double srgb[7] = { 2.4, 1.0 / 1.055, 0.055 / 1.055,
      1.0 / 12.92, 0.04045, 0.0, 0.0 };
   int i;
   if (c->type != IMAGE_CMS_CURVE_PARA)
      return;
   for (i = 0; i < 7; i++)
      if (c->p[i] - srgb[i] > 1e-4 || srgb[i] - c->p[i] > 1e-4)
         return;
   c->type = IMAGE_CMS_CURVE_SRGB;
}

static void cms_mul33(double *o, const double *a, const double *b)
{
   int r, c;
   for (r = 0; r < 3; r++)
      for (c = 0; c < 3; c++)
         o[r * 3 + c] = a[r * 3 + 0] * b[0 * 3 + c]
                      + a[r * 3 + 1] * b[1 * 3 + c]
                      + a[r * 3 + 2] * b[2 * 3 + c];
}

static bool cms_inv33(double *o, const double *m)
{
   double det = m[0] * (m[4] * m[8] - m[5] * m[7])
              - m[1] * (m[3] * m[8] - m[5] * m[6])
              + m[2] * (m[3] * m[7] - m[4] * m[6]);
   if (det > -1e-12 && det < 1e-12)
      return false;
   det  = 1.0 / det;
   o[0] =  (m[4] * m[8] - m[5] * m[7]) * det;
   o[1] = -(m[1] * m[8] - m[2] * m[7]) * det;
   o[2] =  (m[1] * m[5] - m[2] * m[4]) * det;
   o[3] = -(m[3] * m[8] - m[5] * m[6]) * det;
   o[4] =  (m[0] * m[8] - m[2] * m[6]) * det;
   o[5] = -(m[0] * m[5] - m[2] * m[3]) * det;
   o[6] =  (m[3] * m[7] - m[4] * m[6]) * det;
   o[7] = -(m[0] * m[7] - m[1] * m[6]) * det;
   o[8] =  (m[0] * m[4] - m[1] * m[3]) * det;
   return true;
}

/* Primaries (columns, any scale) and their white to D50 by Bradford */
static bool cms_to_d50(double *out, const double *prim, const double *w)
{
   static const double brad[9] = {
       0.8951,  0.2664, -0.1614,
      -0.7502,  1.7135,  0.0367,
       0.0389, -0.0685,  1.0296 };
   static const double d50[3] = { 0.9642, 1.0, 0.8249 };
   double ibrad[9], ws[3], ds[3], diag[9], t[9], a[9];
   int    i;
   if (!cms_inv33(ibrad, brad) || w[1] <= 0.0)
      return false;
   for (i = 0; i < 3; i++)
   {
      ws[i] = brad[i * 3] * w[0] + brad[i * 3 + 1] * w[1]
            + brad[i * 3 + 2] * w[2];
      ds[i] = brad[i * 3] * d50[0] + brad[i * 3 + 1] * d50[1]
            + brad[i * 3 + 2] * d50[2];
      if (ws[i] > -1e-12 && ws[i] < 1e-12)
         return false;
   }
   memset(diag, 0, sizeof(diag));
   for (i = 0; i < 3; i++)
      diag[i * 4] = ds[i] / ws[i];
   cms_mul33(t, diag, brad);
   cms_mul33(a, ibrad, t);
   cms_mul33(out, a, prim);
   return true;
}

/* ---- spaces -------------------------------------------------------- */

void image_cms_space_srgb(struct image_cms_space *s)
{
   memset(s, 0, sizeof(*s));
}

void image_cms_space_set_gamma(struct image_cms_space *s, double exponent)
{
   int c;
   bool srgb = exponent > 2.2 * 0.99 && exponent < 2.2 * 1.01;
   for (c = 0; c < 3; c++)
   {
      memset(&s->curve[c], 0, sizeof(s->curve[c]));
      if (srgb || exponent <= 0.0)
         continue;
      s->curve[c].type = IMAGE_CMS_CURVE_PARA;
      s->curve[c].p[0] = exponent;
      s->curve[c].p[1] = 1.0;
   }
}

bool image_cms_space_set_primaries(struct image_cms_space *s,
      const double xy[8])
{
   double prim[9], ip[9], w[3], sc[3], m[9];
   int    c, r;
   for (c = 0; c < 4; c++)
      if (xy[c * 2 + 1] <= 0.0)
         return false;
   for (c = 0; c < 3; c++)
   {
      double x = xy[2 + c * 2], y = xy[3 + c * 2];
      prim[0 * 3 + c] = x / y;
      prim[1 * 3 + c] = 1.0;
      prim[2 * 3 + c] = (1.0 - x - y) / y;
   }
   w[0] = xy[0] / xy[1];
   w[1] = 1.0;
   w[2] = (1.0 - xy[0] - xy[1]) / xy[1];
   if (!cms_inv33(ip, prim))
      return false;
   for (r = 0; r < 3; r++)
      sc[r] = ip[r * 3] * w[0] + ip[r * 3 + 1] * w[1] + ip[r * 3 + 2] * w[2];
   for (r = 0; r < 3; r++)
      for (c = 0; c < 3; c++)
         prim[r * 3 + c] *= sc[c];
   if (!cms_to_d50(m, prim, w))
      return false;
   memcpy(s->to_xyz, m, sizeof(m));
   s->has_matrix = true;
   return true;
}

bool image_cms_space_set_endpoints(struct image_cms_space *s,
      const double xyz[9])
{
   double prim[9], w[3], m[9];
   int    r, c;
   for (c = 0; c < 3; c++)
      for (r = 0; r < 3; r++)
         prim[r * 3 + c] = xyz[c * 3 + r];
   for (r = 0; r < 3; r++)
      w[r] = prim[r * 3] + prim[r * 3 + 1] + prim[r * 3 + 2];
   /* Adapted, white lands on D50 at Y 1 whatever the scale */
   if (!cms_inv33(m, prim) || !cms_to_d50(m, prim, w))
      return false;
   memcpy(s->to_xyz, m, sizeof(m));
   s->has_matrix = true;
   return true;
}

/* ---- ICC ----------------------------------------------------------- */

#define CMS_SIG(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) \
      | ((uint32_t)(c) << 8) | (uint32_t)(d))

static uint32_t cms_be32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8) | p[3];
}

static double cms_s15f16(const uint8_t *p)
{
   uint32_t v = cms_be32(p);
   return (v & 0x80000000u) ? -(double)(~v + 1u) / 65536.0
                            : (double)v / 65536.0;
}

/* The profile's length as far as it can be trusted */
static size_t cms_icc_len(const uint8_t *icc, size_t len)
{
   size_t n;
   if (!icc || len < 132)
      return 0;
   n = cms_be32(icc);
   return (n >= 132 && n <= len) ? n : 0;
}

static bool cms_icc_tag(const uint8_t *icc, size_t len, uint32_t sig,
      const uint8_t **data, size_t *size)
{
   uint32_t count = cms_be32(icc + 128), i;
   if (count > 1024 || 132 + (size_t)count * 12 > len)
      return false;
   for (i = 0; i < count; i++)
   {
      const uint8_t *t   = icc + 132 + i * 12;
      uint32_t       off = cms_be32(t + 4);
      uint32_t       sz  = cms_be32(t + 8);
      if (cms_be32(t) != sig)
         continue;
      if (off > len || sz > len - off || sz < 8)
         return false;
      *data = icc + off;
      *size = sz;
      return true;
   }
   return false;
}

static bool cms_icc_xyz(const uint8_t *icc, size_t len, uint32_t sig,
      double *col)
{
   const uint8_t *d;
   size_t         n;
   if (     !cms_icc_tag(icc, len, sig, &d, &n) || n < 20
         || cms_be32(d) != CMS_SIG('X', 'Y', 'Z', ' '))
      return false;
   col[0] = cms_s15f16(d + 8);
   col[1] = cms_s15f16(d + 12);
   col[2] = cms_s15f16(d + 16);
   return true;
}

static bool cms_icc_curve(const uint8_t *icc, size_t len, uint32_t sig,
      struct image_cms_curve *c)
{
   static const unsigned para_n[5] = { 1, 3, 4, 5, 7 };
   const uint8_t *d;
   size_t         n;
   uint32_t       type;
   double         p[7];
   unsigned       i, fn;

   if (!cms_icc_tag(icc, len, sig, &d, &n) || n < 12)
      return false;
   type = cms_be32(d);
   memset(c, 0, sizeof(*c));
   if (type == CMS_SIG('c', 'u', 'r', 'v'))
   {
      uint32_t count = cms_be32(d + 8);
      if (count > (n - 12) / 2)
         return false;
      c->type = IMAGE_CMS_CURVE_PARA;
      c->p[1] = 1.0;
      if (count == 0)
         c->p[0] = 1.0;
      else if (count == 1)
      {
         c->p[0] = (double)((d[12] << 8) | d[13]) / 256.0;
         if (c->p[0] <= 0.0)
            return false;
      }
      else
      {
         c->type  = IMAGE_CMS_CURVE_TABLE;
         c->table = d + 12;
         c->n     = count;
      }
      return true;
   }
   if (type != CMS_SIG('p', 'a', 'r', 'a'))
      return false;
   fn = (unsigned)((d[8] << 8) | d[9]);
   if (fn > 4 || n < 12 + 4 * (size_t)para_n[fn])
      return false;
   memset(p, 0, sizeof(p));
   for (i = 0; i < para_n[fn]; i++)
      p[i] = cms_s15f16(d + 12 + 4 * i);
   if (p[0] <= 0.0 || p[0] > 16.0)
      return false;
   /* Every form as x >= d ? (a x + b)^g + e : c x + f */
   c->type = IMAGE_CMS_CURVE_PARA;
   c->p[0] = p[0];
   switch (fn)
   {
      case 0:
         c->p[1] = 1.0;
         break;
      case 1:
      case 2:
         if (p[1] == 0.0)
            return false;
         c->p[1] = p[1];
         c->p[2] = p[2];
         c->p[4] = -p[2] / p[1];
         if (fn == 2)
         {
            c->p[5] = p[3];
            c->p[6] = p[3];
         }
         break;
      default:
         c->p[1] = p[1];
         c->p[2] = p[2];
         c->p[3] = p[3];
         c->p[4] = p[4];
         if (fn == 4)
         {
            c->p[5] = p[5];
            c->p[6] = p[6];
         }
         break;
   }
   return true;
}

bool image_cms_icc_is_gray(const uint8_t *icc, size_t len)
{
   len = cms_icc_len(icc, len);
   return len && cms_be32(icc + 16) == CMS_SIG('G', 'R', 'A', 'Y');
}

bool image_cms_space_from_icc(struct image_cms_space *s,
      const uint8_t *icc, size_t len)
{
   struct image_cms_space t;
   uint32_t cs;
   len = cms_icc_len(icc, len);
   if (!len || cms_be32(icc + 20) != CMS_SIG('X', 'Y', 'Z', ' '))
      return false;
   memset(&t, 0, sizeof(t));
   cs = cms_be32(icc + 16);
   if (cs == CMS_SIG('G', 'R', 'A', 'Y'))
   {
      if (!cms_icc_curve(icc, len, CMS_SIG('k', 'T', 'R', 'C'), &t.curve[0]))
         return false;
      t.curve[1] = t.curve[0];
      t.curve[2] = t.curve[0];
   }
   else if (cs == CMS_SIG('R', 'G', 'B', ' '))
   {
      double col[3];
      int    c, r;
      static const uint32_t xyz[3] = {
         CMS_SIG('r', 'X', 'Y', 'Z'), CMS_SIG('g', 'X', 'Y', 'Z'),
         CMS_SIG('b', 'X', 'Y', 'Z') };
      static const uint32_t trc[3] = {
         CMS_SIG('r', 'T', 'R', 'C'), CMS_SIG('g', 'T', 'R', 'C'),
         CMS_SIG('b', 'T', 'R', 'C') };
      for (c = 0; c < 3; c++)
      {
         if (     !cms_icc_xyz(icc, len, xyz[c], col)
               || !cms_icc_curve(icc, len, trc[c], &t.curve[c]))
            return false;
         for (r = 0; r < 3; r++)
            t.to_xyz[r * 3 + c] = col[r];
      }
      t.has_matrix = true;
   }
   else
      return false;
   cms_curve_srgb(&t.curve[0]);
   cms_curve_srgb(&t.curve[1]);
   cms_curve_srgb(&t.curve[2]);
   *s = t;
   return true;
}

/* ---- the transform ------------------------------------------------- */

static void cms_srgb_from_d50(double *out)
{
   static const double srgb_xy[8] = {
      0.3127, 0.3290, 0.64, 0.33, 0.30, 0.60, 0.15, 0.06 };
   struct image_cms_space s;
   image_cms_space_srgb(&s);
   image_cms_space_set_primaries(&s, srgb_xy);
   cms_inv33(out, s.to_xyz);
}

static int cms_round(double v)
{
   return (int)(v + 0.5);
}

image_cms_t *image_cms_new(const struct image_cms_space *s, unsigned flags)
{
   return image_cms_new_with_scratch(s, flags, NULL);
}

image_cms_t *image_cms_new_with_scratch(const struct image_cms_space *s,
      unsigned flags, double scratch[3][256])
{
   double   m[9], (*lin)[256] = scratch;
   const double *lc[3];
   bool     matrix = false;
   unsigned c, v, code;
   int      i;
   image_cms_t *cms;

   if (!s)
      return NULL;
   if (s->has_matrix)
   {
      double inv[9];
      cms_srgb_from_d50(inv);
      cms_mul33(m, inv, s->to_xyz);
      for (i = 0; i < 9; i++)
      {
         double want = (i % 4 == 0) ? 1.0 : 0.0;
         /* Beyond what Q13 holds against Q14 light in 32 bits */
         if (m[i] > 3.9 || m[i] < -3.9)
            return NULL;
         if (m[i] - want > 1.0 / 1024 || want - m[i] > 1.0 / 1024)
            matrix = true;
      }
   }
   if (     !matrix
         && s->curve[0].type == IMAGE_CMS_CURVE_SRGB
         && s->curve[1].type == IMAGE_CMS_CURVE_SRGB
         && s->curve[2].type == IMAGE_CMS_CURVE_SRGB)
      return NULL;

   if (!lin && !(lin = (double (*)[256])malloc(3 * sizeof(*lin))))
      return NULL;

   /* Without a matrix: no transform if every code maps to itself */
   /* Most profiles give the three channels one curve: made once */
   for (c = 0; c < 3; c++)
   {
      lc[c] = lin[c];
      if (c && cms_curve_same(&s->curve[c], &s->curve[0]))
      {
         lc[c] = lc[0];
         continue;
      }
      for (v = 0; v < 256; v++)
         lin[c][v] = cms_curve_code(&s->curve[c], v);
   }
   if (!matrix)
   {
      /* Each light between its own code's boundaries */
      bool same = true;
      for (c = 0; c < 3 && same; c++)
         for (v = 0; v < 256; v++)
            if (     (v   && lc[c][v] <  cms_srgb_mid[v - 1])
                  || (v < 255 && lc[c][v] >= cms_srgb_mid[v]))
            {
               same = false;
               break;
            }
      if (same)
      {
         if (!scratch) free(lin);
         return NULL;
      }
   }

   if (!(cms = (image_cms_t*)calloc(1, sizeof(*cms))))
   {
      if (!scratch) free(lin);
      return NULL;
   }
   cms->matrix = matrix;
   for (i = 0; i < 9; i++)
   {
      double q = m[i] * (1 << CMS_M_BITS);
      cms->m[i] = (int32_t)(q < 0.0 ? q - 0.5 : q + 0.5);
   }
   if (!matrix)
      for (i = 0; i < 9; i++)
         cms->m[i] = (i % 4 == 0) ? (1 << CMS_M_BITS) : 0;
   for (i = 0; i < 9; i++)
      cms->m16[i] = (int16_t)cms->m[i];
   for (c = 0; c < 3; c++)
      for (v = 0; v < 256; v++)
      {
         cms->in[c][v]     = (uint16_t)cms_round(lc[c][v] * CMS_LIN_ONE);
         cms->direct[c][v] = (uint8_t)cms_code(lc[c][v]);
      }
   if (!scratch) free(lin);
   /* Light to code in one walk up the boundaries */
   for (i = 0, code = 0; i <= CMS_LIN_ONE; i++)
   {
      double l = (double)i / CMS_LIN_ONE;
      while (code < 255 && cms_srgb_mid[code] <= l)
         code++;
      cms->out[i] = (uint8_t)code;
   }

   if (flags & IMAGE_CMS_10BIT)
   {
      cms->in10  = (uint16_t*)malloc(3 * 1024 * sizeof(uint16_t));
      cms->out10 = (uint16_t*)malloc((CMS_LIN_ONE + 1) * sizeof(uint16_t));
      if (!cms->in10 || !cms->out10)
      {
         image_cms_free(cms);
         return NULL;
      }
      for (c = 0; c < 3; c++)
         for (v = 0; v < 1024; v++)
            cms->in10[c * 1024 + v] = (uint16_t)cms_round(
                  cms_curve_eval(&s->curve[c], v / 1023.0) * CMS_LIN_ONE);
      for (i = 0; i <= CMS_LIN_ONE; i++)
         cms->out10[i] = (uint16_t)cms_round(
               cms_srgb_encode((double)i / CMS_LIN_ONE) * 1023.0);
   }
   return cms;
}

void image_cms_free(image_cms_t *cms)
{
   if (!cms)
      return;
   free(cms->in10);
   free(cms->out10);
   free(cms);
}

/* Linear Q14 sum of a matrix row, clamped to the table */
static unsigned cms_dot(const int32_t *m, unsigned r, unsigned g,
      unsigned b)
{
   int32_t v = m[0] * (int32_t)r + m[1] * (int32_t)g + m[2] * (int32_t)b;
   if (v <= 0)
      return 0;
   v = (v + (1 << (CMS_M_BITS - 1))) >> CMS_M_BITS;
   return (v > CMS_LIN_ONE) ? CMS_LIN_ONE : (unsigned)v;
}

#if defined(CMS_SSE2) || defined(CMS_NEON)
#define CMS_SIMD 1
/* Four pixels' table indices (R0-3, G0-3, B0-3) through the input
 * tables and the matrix to clamped Q14 light, X0-3, Y0-3, Z0-3 */
static INLINE void cms_quad(const int16_t *k, const uint16_t *tr,
      const uint16_t *tg, const uint16_t *tb, const unsigned *j,
      int16_t *o)
{
#if defined(CMS_SSE2)
   const __m128i rnd = _mm_set1_epi32(1 << (CMS_M_BITS - 1));
   const __m128i lo  = _mm_setzero_si128();
   const __m128i hi  = _mm_set1_epi16(CMS_LIN_ONE);
   /* R and G paired in each lane for pmaddwd, B beside a zero;
    * lanes filled straight from the tables */
   __m128i rg = _mm_cvtsi32_si128(tr[j[0]]);
   __m128i b  = _mm_cvtsi32_si128(tb[j[8]]);
   __m128i x, y, z;
   rg = _mm_insert_epi16(rg, tg[j[4]], 1);
   rg = _mm_insert_epi16(rg, tr[j[1]], 2);
   rg = _mm_insert_epi16(rg, tg[j[5]], 3);
   rg = _mm_insert_epi16(rg, tr[j[2]], 4);
   rg = _mm_insert_epi16(rg, tg[j[6]], 5);
   rg = _mm_insert_epi16(rg, tr[j[3]], 6);
   rg = _mm_insert_epi16(rg, tg[j[7]], 7);
   b  = _mm_insert_epi16(b, tb[j[9]],  2);
   b  = _mm_insert_epi16(b, tb[j[10]], 4);
   b  = _mm_insert_epi16(b, tb[j[11]], 6);
#define CMS_ROW(a) _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32( \
      _mm_madd_epi16(rg, _mm_set1_epi32((uint16_t)k[a] \
            | ((uint32_t)(uint16_t)k[a + 1] << 16))), \
      _mm_madd_epi16(b, _mm_set1_epi32((uint16_t)k[a + 2]))), rnd), \
      CMS_M_BITS)
   x = CMS_ROW(0);
   y = CMS_ROW(3);
   z = CMS_ROW(6);
#undef CMS_ROW
   _mm_storeu_si128((__m128i*)o, _mm_min_epi16(_mm_max_epi16(
               _mm_packs_epi32(x, y), lo), hi));
   _mm_storel_epi64((__m128i*)(o + 8), _mm_min_epi16(_mm_max_epi16(
               _mm_packs_epi32(z, z), lo), hi));
#elif defined(CMS_NEON)
   int16x4_t r = vdup_n_s16(0), g = r, b = r;
   int16x4_t lo = r, hi = vdup_n_s16(CMS_LIN_ONE);
   int32x4_t x, y, z;
   r = vset_lane_s16((int16_t)tr[j[0]],  r, 0);
   g = vset_lane_s16((int16_t)tg[j[4]],  g, 0);
   b = vset_lane_s16((int16_t)tb[j[8]],  b, 0);
   r = vset_lane_s16((int16_t)tr[j[1]],  r, 1);
   g = vset_lane_s16((int16_t)tg[j[5]],  g, 1);
   b = vset_lane_s16((int16_t)tb[j[9]],  b, 1);
   r = vset_lane_s16((int16_t)tr[j[2]],  r, 2);
   g = vset_lane_s16((int16_t)tg[j[6]],  g, 2);
   b = vset_lane_s16((int16_t)tb[j[10]], b, 2);
   r = vset_lane_s16((int16_t)tr[j[3]],  r, 3);
   g = vset_lane_s16((int16_t)tg[j[7]],  g, 3);
   b = vset_lane_s16((int16_t)tb[j[11]], b, 3);
   x = vmlal_n_s16(vmlal_n_s16(vmull_n_s16(r, k[0]), g, k[1]), b, k[2]);
   y = vmlal_n_s16(vmlal_n_s16(vmull_n_s16(r, k[3]), g, k[4]), b, k[5]);
   z = vmlal_n_s16(vmlal_n_s16(vmull_n_s16(r, k[6]), g, k[7]), b, k[8]);
   vst1_s16(o,     vmin_s16(vmax_s16(vqmovn_s32(
               vrshrq_n_s32(x, CMS_M_BITS)), lo), hi));
   vst1_s16(o + 4, vmin_s16(vmax_s16(vqmovn_s32(
               vrshrq_n_s32(y, CMS_M_BITS)), lo), hi));
   vst1_s16(o + 8, vmin_s16(vmax_s16(vqmovn_s32(
               vrshrq_n_s32(z, CMS_M_BITS)), lo), hi));
#endif
}
#endif

void image_cms_row(const image_cms_t *cms, uint32_t *px, size_t n,
      bool rgba)
{
   unsigned rs = rgba ? 0 : 16, bs = rgba ? 16 : 0;
   size_t   i;
   if (!cms->matrix)
   {
#if defined(LSB_FIRST)
      /* The words are these bytes; per byte is twice as fast */
      image_cms_row_bytes(cms, (uint8_t*)px, n, rgba);
#else
      const uint8_t *dr = cms->direct[0], *dg = cms->direct[1],
                    *db = cms->direct[2];
      for (i = 0; i < n; i++)
      {
         uint32_t p = px[i];
         px[i] = (p & 0xFF000000u)
               | ((uint32_t)dr[(p >> rs) & 0xFF] << rs)
               | ((uint32_t)dg[(p >> 8) & 0xFF] << 8)
               | ((uint32_t)db[(p >> bs) & 0xFF] << bs);
      }
#endif
      return;
   }
   i = 0;
#if defined(CMS_SIMD)
   for (; i + 4 <= n; i += 4)
   {
      const uint8_t *ot = cms->out;
      unsigned j[12];
      int16_t  o[12];
      int      k;
      for (k = 0; k < 4; k++)
      {
         uint32_t p = px[i + k];
         j[k]     = (p >> rs) & 0xFF;
         j[k + 4] = (p >> 8)  & 0xFF;
         j[k + 8] = (p >> bs) & 0xFF;
      }
      cms_quad(cms->m16, cms->in[0], cms->in[1], cms->in[2], j, o);
      for (k = 0; k < 4; k++)
         px[i + k] = (px[i + k] & 0xFF000000u)
                   | ((uint32_t)ot[o[k]] << rs)
                   | ((uint32_t)ot[o[k + 4]] << 8)
                   | ((uint32_t)ot[o[k + 8]] << bs);
   }
#endif
   for (; i < n; i++)
   {
      uint32_t p = px[i];
      unsigned r = cms->in[0][(p >> rs) & 0xFF];
      unsigned g = cms->in[1][(p >> 8) & 0xFF];
      unsigned b = cms->in[2][(p >> bs) & 0xFF];
      px[i] = (p & 0xFF000000u)
            | ((uint32_t)cms->out[cms_dot(cms->m,     r, g, b)] << rs)
            | ((uint32_t)cms->out[cms_dot(cms->m + 3, r, g, b)] << 8)
            | ((uint32_t)cms->out[cms_dot(cms->m + 6, r, g, b)] << bs);
   }
}

void image_cms_row_bytes(const image_cms_t *cms, uint8_t *px, size_t n,
      bool rgba)
{
   unsigned ri = rgba ? 0 : 2, bi = rgba ? 2 : 0;
   size_t   i;
   if (!cms->matrix)
   {
      for (i = 0; i < n; i++, px += 4)
      {
         px[ri] = cms->direct[0][px[ri]];
         px[1]  = cms->direct[1][px[1]];
         px[bi] = cms->direct[2][px[bi]];
      }
      return;
   }
   i = 0;
#if defined(CMS_SIMD)
   for (; i + 4 <= n; i += 4, px += 16)
   {
      const uint8_t *ot = cms->out;
      unsigned j[12];
      int16_t  o[12];
      int      k;
      for (k = 0; k < 4; k++)
      {
         j[k]     = px[k * 4 + ri];
         j[k + 4] = px[k * 4 + 1];
         j[k + 8] = px[k * 4 + bi];
      }
      cms_quad(cms->m16, cms->in[0], cms->in[1], cms->in[2], j, o);
      for (k = 0; k < 4; k++)
      {
         px[k * 4 + ri] = ot[o[k]];
         px[k * 4 + 1]  = ot[o[k + 4]];
         px[k * 4 + bi] = ot[o[k + 8]];
      }
   }
#endif
   for (; i < n; i++, px += 4)
   {
      unsigned r = cms->in[0][px[ri]];
      unsigned g = cms->in[1][px[1]];
      unsigned b = cms->in[2][px[bi]];
      px[ri] = cms->out[cms_dot(cms->m,     r, g, b)];
      px[1]  = cms->out[cms_dot(cms->m + 3, r, g, b)];
      px[bi] = cms->out[cms_dot(cms->m + 6, r, g, b)];
   }
}

void image_cms_row_rgba8(const image_cms_t *cms, uint32_t *dst,
      const uint8_t *src, size_t n)
{
   size_t i;
   if (!cms->matrix)
   {
      for (i = 0; i < n; i++, src += 4)
         dst[i] = ((uint32_t)src[3] << 24)
                | ((uint32_t)cms->direct[2][src[2]] << 16)
                | ((uint32_t)cms->direct[1][src[1]] << 8)
                |  (uint32_t)cms->direct[0][src[0]];
      return;
   }
   i = 0;
#if defined(CMS_SIMD)
   for (; i + 4 <= n; i += 4, src += 16)
   {
      const uint8_t *ot = cms->out;
      unsigned j[12];
      int16_t  o[12];
      int      k;
      for (k = 0; k < 4; k++)
      {
         j[k]     = src[k * 4];
         j[k + 4] = src[k * 4 + 1];
         j[k + 8] = src[k * 4 + 2];
      }
      cms_quad(cms->m16, cms->in[0], cms->in[1], cms->in[2], j, o);
      for (k = 0; k < 4; k++)
         dst[i + k] = ((uint32_t)src[k * 4 + 3] << 24)
                    | ((uint32_t)ot[o[k + 8]] << 16)
                    | ((uint32_t)ot[o[k + 4]] << 8)
                    |  (uint32_t)ot[o[k]];
   }
#endif
   for (; i < n; i++, src += 4)
   {
      unsigned r = cms->in[0][src[0]];
      unsigned g = cms->in[1][src[1]];
      unsigned b = cms->in[2][src[2]];
      dst[i] = ((uint32_t)src[3] << 24)
             | ((uint32_t)cms->out[cms_dot(cms->m + 6, r, g, b)] << 16)
             | ((uint32_t)cms->out[cms_dot(cms->m + 3, r, g, b)] << 8)
             |  (uint32_t)cms->out[cms_dot(cms->m,     r, g, b)];
   }
}

void image_cms_row_2101010(const image_cms_t *cms, uint32_t *px,
      size_t n)
{
   const uint16_t *ir = cms->in10, *ig = cms->in10 + 1024,
                  *ib = cms->in10 + 2048;
   size_t i;
   if (!ir)
      return;
   i = 0;
#if defined(CMS_SIMD)
   for (; i + 4 <= n; i += 4)
   {
      const uint16_t *ot = cms->out10;
      unsigned j[12];
      int16_t  o[12];
      int      k;
      for (k = 0; k < 4; k++)
      {
         uint32_t p = px[i + k];
         j[k]     = (p >> 20) & 0x3FF;
         j[k + 4] = (p >> 10) & 0x3FF;
         j[k + 8] =  p        & 0x3FF;
      }
      cms_quad(cms->m16, ir, ig, ib, j, o);
      for (k = 0; k < 4; k++)
         px[i + k] = (px[i + k] & 0xC0000000u)
                   | ((uint32_t)ot[o[k]] << 20)
                   | ((uint32_t)ot[o[k + 4]] << 10)
                   |  (uint32_t)ot[o[k + 8]];
   }
#endif
   for (; i < n; i++)
   {
      uint32_t p = px[i];
      unsigned r = ir[(p >> 20) & 0x3FF];
      unsigned g = ig[(p >> 10) & 0x3FF];
      unsigned b = ib[p & 0x3FF];
      px[i] = (p & 0xC0000000u)
            | ((uint32_t)cms->out10[cms_dot(cms->m,     r, g, b)] << 20)
            | ((uint32_t)cms->out10[cms_dot(cms->m + 3, r, g, b)] << 10)
            |  (uint32_t)cms->out10[cms_dot(cms->m + 6, r, g, b)];
   }
}
