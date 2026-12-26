/*
RT_RECIPE_PISTOL_R42.C

Native versioned C11 recipe provider for first-person M6D Pistol R42
(weapons/pistol/fp/fp, recipe_version = 42).
*/

#include "rt_recipe_pistol_r42.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- Exact retail fingerprints & protected cover face-set SHA-256 ---------- */

/* From build/handoff/pistol-r42/retail.json */
static const uint8_t k_pistol_r42_retail_uv_sha256[2][32] = {
	/* Part 0: weapons/pistol/fp/shaders/silver (1,156 tris, 1,283 verts) */
	{
		0x38u, 0x43u, 0x46u, 0x09u, 0x32u, 0x5eu, 0x29u, 0x4cu,
		0x53u, 0x3au, 0xd8u, 0x7eu, 0x72u, 0xedu, 0x0cu, 0x9eu,
		0x50u, 0x4du, 0x69u, 0xd9u, 0x2fu, 0x58u, 0xd8u, 0x0du,
		0xc7u, 0xb6u, 0x18u, 0xd5u, 0x8du, 0x42u, 0xf7u, 0x23u
	},
	/* Part 1: weapons/pistol/fp/shaders/black (276 tris, 317 verts) */
	{
		0x5au, 0xb4u, 0x14u, 0xcbu, 0x51u, 0x66u, 0x00u, 0x3bu,
		0x48u, 0x5du, 0x7du, 0xd1u, 0x2bu, 0x0cu, 0x41u, 0x5fu,
		0x8bu, 0xf6u, 0x27u, 0x5fu, 0xb2u, 0x62u, 0x5cu, 0x56u,
		0x84u, 0x0fu, 0x01u, 0x84u, 0x85u, 0x80u, 0x8bu, 0x46u
	}
};

/* Canonical SHA-256 over the sorted 1,444 protected cover triangles (part 0,
 * chart 54, min(x0,x1,x2)*1000 < 16.5 mm, -0.0f normalized to +0.0f) from
 * R42 / Near / Compact. */
static const uint8_t k_pistol_r42_protected_cover_sha256[32] = {
	0x79u, 0x6au, 0x0au, 0x35u, 0x54u, 0xc8u, 0x2au, 0xd7u,
	0x55u, 0x9fu, 0x4du, 0x03u, 0xe7u, 0x3cu, 0x29u, 0x00u,
	0xebu, 0x9eu, 0xadu, 0x1eu, 0xdfu, 0x72u, 0x7eu, 0x50u,
	0xe6u, 0x7au, 0xe5u, 0xfeu, 0xeeu, 0x4au, 0x72u, 0x98u
};

static const char *const k_pistol_r42_node_names[7] = {
	"frame gun",
	"frame magazine",
	"frame slide",
	"frame slide_release",
	"frame trigger",
	"frame bullet",
	"frame chamber_button"
};

/* Exact 9-batch order matching geometry/{near,compact}-batches.json */
struct rtp_batch_spec
{
	uint16_t part_id;
	int16_t  rigid_node;
};

static const struct rtp_batch_spec k_pistol_r42_batches[RT_RECIPE_PISTOL_R42_BATCH_COUNT] = {
	{ 0u, 0 }, /* frame gun (silver) */
	{ 0u, 1 }, /* frame magazine (silver) */
	{ 0u, 2 }, /* frame slide (silver, 1.15x runtime bone scale) */
	{ 0u, 3 }, /* frame slide_release (silver) */
	{ 0u, 4 }, /* frame trigger (silver) */
	{ 0u, 6 }, /* frame chamber_button (silver) */
	{ 1u, 0 }, /* frame gun (black) */
	{ 1u, 1 }, /* frame magazine (black) */
	{ 1u, 2 }  /* frame slide (black, 1.15x runtime bone scale) */
};

/* ---------- Embedded 2048x2048 atlas.json table (8-texel gutters, top-left origin) ---------- */

static const struct rt_pistol_r42_atlas_chart k_pistol_r42_atlas_part0[63] = {
	{ 0u,  0u, {    0u,    0u, 512u, 512u }, { 325.14168001831081, 409.2924485932204 }, { 420.11735603624095, 506.71661558040523 }, 0x04u },
	{ 0u,  1u, {    0u, 1024u, 256u, 146u }, { 504.01844296625956, 5.9357783949553999 }, { 506.72466982701468, 5.9357783949553999 }, 0x04u },
	{ 0u,  2u, {  256u, 1024u, 256u, 146u }, { 8.9158496404297409, 194.98505481056398 }, { 292.9408020739686, 259.03242384843543 }, 0x04u },
	{ 0u,  3u, {  512u, 1024u, 256u, 146u }, { 325.03697481238873, 481.71623410485785 }, { 330.57829647964923, 506.84548352615548 }, 0x04u },
	{ 0u,  4u, {  768u, 1024u, 256u, 146u }, { 504.04260570608773, 5.806910449205156 }, { 507.39317229559407, 5.806910449205156 }, 0x04u },
	{ 0u,  5u, { 1024u, 1024u, 256u, 146u }, { 414.74517354777754, 481.71623410485785 }, { 420.28649521503803, 506.84548352615548 }, 0x04u },
	{ 0u,  6u, {  512u,    0u, 512u, 512u }, { 67.067510160227798, 46.658049252032633 }, { 353.4120856172708, 112.50956953040755 }, 0x04u },
	{ 0u,  7u, { 1024u,    0u, 512u, 512u }, { 67.075564406837188, 46.658049252032633 }, { 353.42013986388019, 112.50956953040755 }, 0x04u },
	{ 0u,  8u, { 1280u, 1024u, 256u, 146u }, { 48.075596655285324, 334.94369814193874 }, { 61.348995067560502, 359.94407961748618 }, 0x40u },
	{ 0u,  9u, { 1536u, 1024u, 256u, 146u }, { 6.4593044245657163, 113.93517118026965 }, { 62.516860825922073, 141.12630773357125 }, 0x01u },
	{ 0u, 10u, { 1792u, 1024u, 256u, 146u }, { 13.426227741688281, 198.21480770092944 }, { 292.29646234521738, 254.27236410228579 }, 0x01u },
	{ 0u, 11u, {  512u,  512u, 512u, 512u }, { 72.71353703341012, 27.20704369035511 }, { 425.68284044332972, 304.14425910763032 }, 0x01u },
	{ 0u, 12u, { 1024u,  512u, 512u, 512u }, { 72.721591280019751, 58.006482724663535 }, { 425.56202674418864, 304.14425910763032 }, 0x01u },
	{ 0u, 13u, {    0u, 1170u, 256u, 146u }, { 441.2919703723278, 356.20690919072911 }, { 500.57122541744053, 371.41332678925789 }, 0x04u },
	{ 0u, 14u, {  256u, 1170u, 256u, 146u }, { 81.371852138504877, 10.325342797073152 }, { 142.97073020712148, 47.310443227393286 }, 0x04u },
	{ 0u, 15u, {  512u, 1170u, 256u, 146u }, { 228.54710043189334, 326.18067783092215 }, { 358.83259358539044, 340.48501980919934 }, 0x02u },
	{ 0u, 16u, {  768u, 1170u, 256u, 146u }, { 382.74565176867009, 176.83078295299833 }, { 443.95792600003614, 320.90514630177154 }, 0x02u },
	{ 0u, 17u, { 1024u, 1170u, 256u, 146u }, { 382.75370601527948, 176.83078295299833 }, { 443.96598024664559, 320.90514630177154 }, 0x02u },
	{ 0u, 18u, { 1280u, 1170u, 256u, 146u }, { 149.89738229119709, 54.92170627326707 }, { 175.54210349549589, 61.75170739803 }, 0x04u },
	{ 0u, 19u, { 1536u, 1170u, 256u, 146u }, { 150.03430448355672, 13.039623904437549 }, { 173.35940266435114, 44.612270613247553 }, 0x04u },
	{ 0u, 20u, { 1792u, 1170u, 256u, 146u }, { 149.91349078441587, 54.92170627326707 }, { 175.42934404296417, 61.75170739803 }, 0x04u },
	{ 0u, 21u, {    0u, 1316u, 256u, 146u }, { 438.0702717285717, 268.97136416442299 }, { 457.01385975385807, 299.25533141573055 }, 0x02u },
	{ 0u, 22u, {  256u, 1316u, 256u, 146u }, { 203.02319292673565, 13.039623904437549 }, { 282.53471545463617, 44.612270613247553 }, 0x04u },
	{ 0u, 23u, {  512u, 1316u, 256u, 146u }, { 204.9642663595987, 54.92170627326707 }, { 284.47578888749922, 61.75170739803 }, 0x04u },
	{ 0u, 24u, {  768u, 1316u, 256u, 146u }, { 204.90788663333279, 54.92976051987646 }, { 284.4194091612336, 61.75976164463939 }, 0x04u },
	{ 0u, 25u, { 1024u, 1316u, 256u, 146u }, { 224.76160452547981, 350.16622423368631 }, { 359.29973988873496, 364.34169826621337 }, 0x02u },
	{ 0u, 26u, { 1280u, 1316u, 256u, 146u }, { 256.34230548089909, 314.59867120661897 }, { 286.23966889495568, 329.93395675089801 }, 0x08u },
	{ 0u, 27u, { 1536u, 1316u, 256u, 146u }, { 260.73186988301677, 301.58300868584433 }, { 350.81056396243753, 321.17093643988142 }, 0x01u },
	{ 0u, 28u, { 1792u, 1316u, 256u, 146u }, { 437.93334953621206, 299.26338566233994 }, { 457.00580550724868, 308.28414186485702 }, 0x02u },
	{ 0u, 29u, {    0u, 1462u, 256u, 146u }, { 437.94140378282145, 308.28414186485702 }, { 457.01385975385807, 311.24810461711263 }, 0x02u },
	{ 0u, 30u, {  256u, 1462u, 256u, 146u }, { 42.582600467680976, 466.14737540890633 }, { 66.294302485726334, 498.62209773796809 }, 0x04u },
	{ 0u, 31u, {  512u, 1462u, 256u, 146u }, { 9.0849888192269361, 454.9358641286351 }, { 33.312162620272801, 472.20416885916779 }, 0x04u },
	{ 0u, 32u, {  768u, 1462u, 256u, 146u }, { 102.84447359913922, 217.56916230329443 }, { 153.74731217048577, 239.99218486383688 }, 0x01u },
	{ 0u, 33u, { 1024u, 1462u, 256u, 146u }, { 357.3667207024813, 4.2927120866397397 }, { 424.89352427560937, 10.736109374151937 }, 0x04u },
	{ 0u, 34u, { 1280u, 1462u, 256u, 146u }, { 9.0447175861799849, 147.72273570666172 }, { 64.973406041786106, 188.7027424552393 }, 0x01u },
	{ 0u, 35u, { 1536u, 1462u, 256u, 146u }, { 357.51169714145044, 13.571204180657306 }, { 424.90963276882826, 20.014601468169502 }, 0x04u },
	{ 0u, 36u, { 1792u, 1462u, 256u, 146u }, { 5.1947877068914474, 486.77430097555504 }, { 37.025170307201705, 504.94468132633943 }, 0x04u },
	{ 0u, 37u, {    0u, 1608u, 256u, 146u }, { 315.77459121158972, 259.32237672637348 }, { 342.96572776489165, 313.3180459957257 }, 0x10u },
	{ 0u, 38u, {  256u, 1608u, 256u, 146u }, { 116.16619749107075, 155.19707656017587 }, { 395.80963976910107, 332.39050196676226 }, 0x01u },
	{ 0u, 40u, {  512u, 1608u, 256u, 146u }, { 435.71037747202053, 4.171898387498886 }, { 454.5250975515562, 7.393597031254985 }, 0x04u },
	{ 0u, 41u, {  768u, 1608u, 256u, 146u }, { 437.0071111761323, 4.8162381162501058 }, { 453.50220823216364, 7.522464977005229 }, 0x04u },
	{ 0u, 42u, { 1024u, 1608u, 256u, 146u }, { 490.23762701759284, 9.9709559462598634 }, { 502.99555364686699, 21.826806955282308 }, 0x04u },
	{ 0u, 43u, { 1280u, 1608u, 256u, 146u }, { 468.72473432391121, 9.9709559462598634 }, { 481.48266095318536, 21.826806955282308 }, 0x04u },
	{ 0u, 44u, { 1536u, 1608u, 256u, 146u }, { 7.3855427846455948, 5.7183137365018135 }, { 58.932721084743648, 54.688133121594518 }, 0x01u },
	{ 0u, 45u, { 1792u, 1608u, 256u, 146u }, { 8.0379367600062039, 63.708889324112064 }, { 52.626245989590615, 101.72493332043403 }, 0x01u },
	{ 0u, 46u, {    0u, 1754u, 256u, 146u }, { 487.82135303477577, 154.94739491528478 }, { 508.4402243548148, 280.20703818452239 }, 0x01u },
	{ 0u, 47u, {  256u, 1754u, 256u, 146u }, { 366.95127416765581, 152.11230010877941 }, { 483.70563301737735, 297.73307880655557 }, 0x01u },
	{ 0u, 48u, {  512u, 1754u, 256u, 146u }, { 10.832760333464687, 467.58908555198747 }, { 31.58049959925404, 483.82644671651821 }, 0x04u },
	{ 0u, 49u, {  768u, 1754u, 256u, 146u }, { 25.274024504101451, 204.31187238423809 }, { 81.331580905457798, 247.7403701020703 }, 0x01u },
	{ 0u, 50u, { 1024u, 1754u, 256u, 146u }, { 155.30983601270734, 154.95544916189417 }, { 273.35287431993129, 175.05884869893222 }, 0x01u },
	{ 0u, 51u, { 1280u, 1754u, 256u, 146u }, { 155.31789025931673, 154.95544916189417 }, { 273.23206062079043, 175.05884869893222 }, 0x01u },
	{ 0u, 52u, { 1536u, 1754u, 256u, 146u }, { 429.04146127944523, 382.66510930257618 }, { 453.91297480924231, 407.15001899512254 }, 0x01u },
	{ 0u, 53u, { 1792u, 1754u, 256u, 146u }, { 429.17838347180486, 334.3396296462347 }, { 438.58574351157267, 363.59265333154008 }, 0x01u },
	{ 0u, 54u, { 1536u,    0u, 512u, 512u }, { 37.299014691920974, 25.958635465899505 }, { 472.099463653246, 486.1460697400226 }, 0x01u },
	{ 0u, 55u, { 1536u,  512u, 512u, 512u }, { 214.88709818236748, 124.5426139648366 }, { 458.57638359607978, 343.48925379450202 }, 0x01u },
	{ 0u, 56u, {    0u, 1900u, 256u, 146u }, { 219.59883244886066, 233.7018182619031 }, { 458.64887181556401, 381.77108792893387 }, 0x01u },
	{ 0u, 57u, {  256u, 1900u, 256u, 146u }, { 27.335911636105354, 27.384237115761579 }, { 484.68825110372285, 484.60770863762906 }, 0x01u },
	{ 0u, 58u, {  512u, 1900u, 256u, 146u }, { 59.689820266026096, 77.256132121106461 }, { 445.5204498422579, 434.73581363228413 }, 0x01u },
	{ 0u, 59u, {    0u,  512u, 512u, 512u }, { 12.016734585044988, 3.5436671519664467 }, { 492.04983250470565, 499.94299418190809 }, 0x04u },
	{ 0u, 60u, {  768u, 1900u, 256u, 146u }, { 35.994226741199753, 255.9959728766953 }, { 259.9667164551247, 259.99087919495287 }, 0x04u },
	{ 0u, 61u, { 1024u, 1900u, 256u, 146u }, { 75.951344170385241, 75.967452663604021 }, { 436.00838459656779, 436.02449308978657 }, 0x01u },
	{ 0u, 62u, { 1280u, 1900u, 256u, 146u }, { 257.14773014183811, 316.17730354205924 }, { 285.49867820689178, 328.41975838833287 }, 0x08u },
	{ 0u, 63u, { 1536u, 1900u, 256u, 146u }, { 255.60936903944457, 313.7288125728046 }, { 287.0531478025041, 330.73938141183726 }, 0x08u }
};

static const struct rt_pistol_r42_atlas_chart k_pistol_r42_atlas_part1[34] = {
	{ 1u,  0u, {    0u, 1024u, 341u, 204u }, { 293.95563714675166, 6.7089860694568655 }, { 343.698664206346, 17.276157620976907 }, 0x04u },
	{ 1u,  1u, {  341u, 1024u, 341u, 204u }, { 439.58447009113729, 491.63906592762663 }, { 451.82692493741047, 503.88152077389987 }, 0x04u },
	{ 1u,  2u, {  682u, 1024u, 341u, 204u }, { 439.59252433774668, 491.63906592762663 }, { 451.83497918401986, 503.88152077389987 }, 0x04u },
	{ 1u,  3u, { 1023u, 1024u, 341u, 204u }, { 3.6403181112791296, 298.85261908526098 }, { 38.821267301095965, 449.62811561304693 }, 0x01u },
	{ 1u,  4u, { 1024u,  512u, 512u, 512u }, { 37.798377981703169, 295.63092044150483 }, { 177.87783501221881, 457.36019235806157 }, 0x01u },
	{ 1u,  5u, { 1536u,  512u, 512u, 512u }, { 37.806432228312559, 295.63092044150483 }, { 212.16476282839358, 457.48906030381181 }, 0x01u },
	{ 1u,  6u, { 1364u, 1024u, 341u, 204u }, { 221.83791300627126, 320.76016986280251 }, { 228.53904618528395, 345.88941928410014 }, 0x02u },
	{ 1u,  7u, { 1705u, 1024u, 341u, 204u }, { 313.21334078980362, 189.31486519755322 }, { 354.06447959263141, 214.44411461885088 }, 0x02u },
	{ 1u,  8u, {    0u, 1228u, 341u, 204u }, { 382.87451971442033, 316.90218573690458 }, { 425.14320592050046, 328.3714329086763 }, 0x02u },
	{ 1u,  9u, {  341u, 1228u, 341u, 204u }, { 382.88257396102972, 316.90218573690458 }, { 425.15126016710985, 328.3714329086763 }, 0x02u },
	{ 1u, 10u, {  682u, 1228u, 341u, 204u }, { 306.08533254049348, 222.44198150197542 }, { 348.3540187465735, 247.57123092327311 }, 0x02u },
	{ 1u, 11u, { 1023u, 1228u, 341u, 204u }, { 3.1248463282781538, 353.2429464384735 }, { 38.434663463845233, 388.42389562829021 }, 0x02u },
	{ 1u, 12u, { 1364u, 1228u, 341u, 204u }, { 157.00122780067929, 458.39919017067291 }, { 260.61105618387592, 506.72466982701468 }, 0x02u },
	{ 1u, 13u, { 1705u, 1228u, 341u, 204u }, { 213.58231023164626, 375.40823310751557 }, { 319.5117616383468, 458.27032222492267 }, 0x02u },
	{ 1u, 14u, {    0u, 1432u, 341u, 204u }, { 213.59036447825565, 375.40823310751557 }, { 319.51981588495619, 458.27032222492267 }, 0x02u },
	{ 1u, 15u, {  341u, 1432u, 341u, 204u }, { 163.5976557737699, 458.52805811642315 }, { 262.4393701642075, 506.72466982701468 }, 0x02u },
	{ 1u, 16u, {  682u, 1432u, 341u, 204u }, { 44.467294174278479, 379.15345778088204 }, { 60.446919447308794, 399.90119704667131 }, 0x04u },
	{ 1u, 17u, { 1023u, 1432u, 341u, 204u }, { 177.46706843514016, 55.179442164767558 }, { 203.49839347668944, 75.411709647555853 }, 0x04u },
	{ 1u, 18u, { 1364u, 1432u, 341u, 204u }, { 177.47512268174955, 55.179442164767558 }, { 203.50644772329883, 75.411709647555853 }, 0x04u },
	{ 1u, 19u, { 1705u, 1432u, 341u, 204u }, { 175.2924218506048, 15.359246927941941 }, { 210.34450309467115, 41.777175806742186 }, 0x04u },
	{ 1u, 20u, {    0u, 1636u, 341u, 204u }, { 72.979327171520239, 458.53611236303254 }, { 155.45481245167636, 506.47498818212358 }, 0x01u },
	{ 1u, 21u, {  341u, 1636u, 341u, 204u }, { 311.26421311033118, 231.98626373410298 }, { 336.39346253162921, 238.30079307586493 }, 0x02u },
	{ 1u, 22u, {  682u, 1636u, 341u, 204u }, { 374.15982488306008, 342.03948940481155 }, { 409.0830381813762, 395.26195099966253 }, 0x02u },
	{ 1u, 23u, { 1023u, 1636u, 341u, 204u }, { 14.36857459498694, 159.4336102767154 }, { 48.260844327301101, 175.92870733274663 }, 0x01u },
	{ 1u, 25u, {    0u,    0u, 512u, 512u }, { 65.09421974092696, 338.05263733316337 }, { 162.90499056536248, 450.94095781037754 }, 0x01u },
	{ 1u, 26u, {  512u,    0u, 512u, 512u }, { 230.05324454784932, 397.97623210702704 }, { 302.99250184248763, 447.97699505812193 }, 0x02u },
	{ 1u, 27u, { 1024u,    0u, 512u, 512u }, { 9.9548474530410829, 9.9548474530410829 }, { 501.97266432747443, 501.97266432747443 }, 0x04u },
	{ 1u, 28u, { 1536u,    0u, 512u, 512u }, { 16.406298987162671, 117.94618599174599 }, { 381.87579313485594, 359.70245221920459 }, 0x01u },
	{ 1u, 29u, {    0u,  512u, 512u, 512u }, { 97.987762893676958, 50.032778581367189 }, { 414.10083381902632, 462.02360114489852 }, 0x01u },
	{ 1u, 30u, {  512u,  512u, 512u, 512u }, { 44.00014787093366, 43.975985131105723 }, { 467.9756893892382, 467.95152664940974 }, 0x04u },
	{ 1u, 31u, { 1364u, 1636u, 341u, 204u }, { 44.00820211754305, 43.975985131105723 }, { 467.98374363584759, 467.95152664940974 }, 0x01u },
	{ 1u, 33u, { 1705u, 1636u, 341u, 204u }, { 117.67234160702672, 383.42220848385887 }, { 452.2135287746612, 398.11315429938668 }, 0x05u },
	{ 1u, 34u, {    0u, 1840u, 341u, 204u }, { 107.3709601936166, 345.92163627053787 }, { 107.75756403086733, 352.49390150380032 }, 0x04u },
	{ 1u, 35u, {  341u, 1840u, 341u, 204u }, { 35.986172494590598, 255.97181013686713 }, { 435.99227610334924, 255.97181013686713 }, 0x04u }
};

/* ---------- Math & binary unpack helpers ---------- */

static int rtp_streq_ci(const char *a, const char *b)
{
	if (a == NULL || b == NULL)
		return 0;
	while (*a != '\0' && *b != '\0')
	{
		int ca = tolower((unsigned char)*a);
		int cb = tolower((unsigned char)*b);
		if (ca != cb)
			return 0;
		a++;
		b++;
	}
	return (*a == '\0' && *b == '\0');
}

static uint32_t rtp_read_u32_le(const uint8_t *p)
{
	return ((uint32_t)p[0]) |
	       ((uint32_t)p[1] << 8u) |
	       ((uint32_t)p[2] << 16u) |
	       ((uint32_t)p[3] << 24u);
}

static uint16_t rtp_read_u16_le(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0]) | ((uint16_t)p[1] << 8u));
}

static int16_t rtp_read_i16_le(const uint8_t *p)
{
	return (int16_t)rtp_read_u16_le(p);
}

static float rtp_read_f32_le(const uint8_t *p)
{
	uint32_t bits = rtp_read_u32_le(p);
	float v = 0.0f;
	memcpy(&v, &bits, sizeof(v));
	return v;
}

static uint32_t rtp_f32_bits(float v)
{
	uint32_t bits = 0u;
	if (v == 0.0f)
		v = 0.0f; /* normalize -0.0f to +0.0f */
	memcpy(&bits, &v, sizeof(bits));
	return bits;
}

static void rtp_unpack_11_11_10(uint32_t word, float out_v[3])
{
	int32_t ix = (int32_t)((word & 0x7FFu) << 21u) >> 21;
	int32_t iy = (int32_t)(((word >> 11u) & 0x7FFu) << 21u) >> 21;
	int32_t iz = (int32_t)(((word >> 22u) & 0x3FFu) << 22u) >> 22;
	double x = (double)ix / 1023.0;
	double y = (double)iy / 1023.0;
	double z = (double)iz / 511.0;
	double len = sqrt(x * x + y * y + z * z);
	if (len > 1e-12)
	{
		out_v[0] = (float)(x / len);
		out_v[1] = (float)(y / len);
		out_v[2] = (float)(z / len);
	}
	else
	{
		out_v[0] = 0.0f;
		out_v[1] = 0.0f;
		out_v[2] = 1.0f;
	}
}

static double rtp_clamp01(double v)
{
	if (v < 0.0)
		return 0.0;
	if (v > 1.0)
		return 1.0;
	return v;
}

static double rtp_ramp(double a, double b, double x)
{
	double t = rtp_clamp01((x - a) / (b - a));
	return t * t * (3.0 - 2.0 * t);
}

static double rtp_hinge(double a, double b, double r)
{
	double d = a - b;
	if (d <= -r)
		return 0.0;
	if (d >= r)
		return d;
	return (d + r) * (d + r) / (4.0 * r);
}

static double rtp_cover_curve(double H, const double ys[7])
{
	static const double knots[7] = { 18.0, 26.5, 30.06, 34.0, 37.22, 38.92, 41.0 };
	static const double radii[5] = { 0.55, 0.85, 0.91, 0.77, 0.67 };
	double slopes[6];
	double res;
	int i;

	for (i = 0; i < 6; i++)
		slopes[i] = (ys[i + 1] - ys[i]) / (knots[i + 1] - knots[i]);
	res = ys[0] + slopes[0] * (H - knots[0]);
	for (i = 0; i < 5; i++)
		res += (slopes[i + 1] - slopes[i]) * rtp_hinge(H, knots[i + 1], radii[i]);
	return res;
}

static void rtp_cover_surface_pt(double X, double U, double out_mm[3])
{
	double H = 41.0 - fabs(U - 41.0);
	double x = X - 1.25 * (1.0 - rtp_ramp(14.62, 21.6, X)) * rtp_ramp(26.5, 38.92, H);
	double u = rtp_hinge(x, 21.6, 2.6);
	double v = rtp_hinge(x, 28.36, 2.75);
	double a = (21.6 - X + rtp_hinge(X, 21.6, 2.6)) / 6.98;
	double b = (u - v) / 6.76;
	double y_ctrl[7];
	double z_ctrl[7];
	double Y;
	double Z;
	double sgn;

	y_ctrl[0] = 7.42875;
	y_ctrl[1] = 6.77 + a * (6.98 - 6.77);
	y_ctrl[2] = 6.00 + a * (6.22 - 6.00);
	y_ctrl[3] = 4.17 + a * (5.32 - 4.17) + b * (3.98 - 4.17);
	y_ctrl[4] = 3.22 + a * (4.25 - 3.22) + b * (2.88 - 3.22);
	y_ctrl[5] = 1.94 + a * (2.67 - 1.94);
	y_ctrl[6] = 0.0;

	z_ctrl[0] = 18.0;
	z_ctrl[1] = 26.5;
	z_ctrl[2] = 30.06 + a * (30.36 - 30.06);
	z_ctrl[3] = 33.10 + a * (31.30 - 33.10) + b * (33.92 - 33.10);
	z_ctrl[4] = 35.54 + a * (32.38 - 35.54) + b * (37.21 - 35.54);
	z_ctrl[5] = 36.23 + a * (32.43 - 36.23) + b * (37.93 - 36.23);
	z_ctrl[6] = z_ctrl[5];

	Y = rtp_cover_curve(H, y_ctrl);
	Z = rtp_cover_curve(H, z_ctrl);
	sgn = (41.0 - U > 0.0) ? 1.0 : ((41.0 - U < 0.0) ? -1.0 : 0.0);

	out_mm[0] = x;
	out_mm[1] = sgn * Y;
	out_mm[2] = Z;
}

void rt_recipe_pistol_r42_eval_cover_surface(
	double X,
	double U,
	double out_pos_mm[3],
	double out_nrm[3])
{
	double p_xp[3], p_xm[3], p_up[3], p_um[3];
	double dx[3], du[3], n[3];
	double len;
	int i;

	rtp_cover_surface_pt(X, U, out_pos_mm);
	if (out_nrm == NULL)
		return;
	rtp_cover_surface_pt(X + 0.001, U, p_xp);
	rtp_cover_surface_pt(X - 0.001, U, p_xm);
	rtp_cover_surface_pt(X, U + 0.001, p_up);
	rtp_cover_surface_pt(X, U - 0.001, p_um);
	for (i = 0; i < 3; i++)
	{
		dx[i] = p_xp[i] - p_xm[i];
		du[i] = p_up[i] - p_um[i];
	}
	n[0] = du[1] * dx[2] - du[2] * dx[1];
	n[1] = du[2] * dx[0] - du[0] * dx[2];
	n[2] = du[0] * dx[1] - du[1] * dx[0];
	len = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	if (len > 1e-12)
	{
		out_nrm[0] = n[0] / len;
		out_nrm[1] = n[1] / len;
		out_nrm[2] = n[2] / len;
	}
	else
	{
		out_nrm[0] = 0.0;
		out_nrm[1] = 0.0;
		out_nrm[2] = 1.0;
	}
}

/* ---------- Atlas lookup & UV encode/decode ---------- */

uint32_t rt_recipe_pistol_r42_atlas_chart_count(uint16_t part_id)
{
	if (part_id == 0u)
		return (uint32_t)(sizeof(k_pistol_r42_atlas_part0) / sizeof(k_pistol_r42_atlas_part0[0]));
	if (part_id == 1u)
		return (uint32_t)(sizeof(k_pistol_r42_atlas_part1) / sizeof(k_pistol_r42_atlas_part1[0]));
	return 0u;
}

const struct rt_pistol_r42_atlas_chart *rt_recipe_pistol_r42_find_chart(
	uint16_t part_id,
	uint16_t chart_id)
{
	const struct rt_pistol_r42_atlas_chart *tbl;
	uint32_t count;
	uint32_t i;

	if (part_id == 0u)
	{
		tbl = k_pistol_r42_atlas_part0;
		count = (uint32_t)(sizeof(k_pistol_r42_atlas_part0) / sizeof(k_pistol_r42_atlas_part0[0]));
	}
	else if (part_id == 1u)
	{
		tbl = k_pistol_r42_atlas_part1;
		count = (uint32_t)(sizeof(k_pistol_r42_atlas_part1) / sizeof(k_pistol_r42_atlas_part1[0]));
	}
	else
	{
		return NULL;
	}
	for (i = 0u; i < count; i++)
	{
		if (tbl[i].chart_id == chart_id)
			return &tbl[i];
	}
	return NULL;
}

int rt_recipe_pistol_r42_decode_study_uv(
	const double u512[2],
	uint16_t *out_chart_id,
	double out_p[2])
{
	double ax, ay, fx, fy;
	int ix, iy, cid;

	if (u512 == NULL || out_chart_id == NULL || out_p == NULL)
		return 0;
	ax = -u512[0] / 64.0;
	ay = -u512[1] / 64.0;
	fx = floor(ax);
	fy = floor(ay);
	ix = (int)fx;
	iy = (int)fy;
	cid = ix + 8 * iy;
	if (cid < 0 || cid > 63)
		return 0;
	*out_chart_id = (uint16_t)cid;
	out_p[0] = ((ax - fx) - 0.015) * 512.0 / 0.97;
	out_p[1] = ((ay - fy) - 0.015) * 512.0 / 0.97;
	return 1;
}

int rt_recipe_pistol_r42_encode_uv(
	uint16_t part_id,
	uint16_t chart_id,
	const double p[2],
	float out_bake_uv[2])
{
	const struct rt_pistol_r42_atlas_chart *c;
	int axis;

	if (p == NULL || out_bake_uv == NULL)
		return 0;
	c = rt_recipe_pistol_r42_find_chart(part_id, chart_id);
	if (c == NULL)
		return 0;
	for (axis = 0; axis < 2; axis++)
	{
		double start = (double)c->xywh[axis] + (double)RT_RECIPE_PISTOL_R42_ATLAS_GUTTER;
		double size = (double)c->xywh[axis + 2] - 2.0 * (double)RT_RECIPE_PISTOL_R42_ATLAS_GUTTER;
		double span = c->max_p[axis] - c->min_p[axis];
		double local;
		if (span < 1e-6)
			span = 1e-6;
		local = (p[axis] - c->min_p[axis]) / span;
		out_bake_uv[axis] = (float)((start + size * local) / (double)RT_RECIPE_PISTOL_R42_ATLAS_SIZE);
	}
	return 1;
}

int rt_recipe_pistol_r42_decode_uv(
	uint16_t part_id,
	uint16_t chart_id,
	const float bake_uv[2],
	double out_p[2])
{
	const struct rt_pistol_r42_atlas_chart *c;
	int axis;

	if (bake_uv == NULL || out_p == NULL)
		return 0;
	c = rt_recipe_pistol_r42_find_chart(part_id, chart_id);
	if (c == NULL)
		return 0;
	for (axis = 0; axis < 2; axis++)
	{
		double start = (double)c->xywh[axis] + (double)RT_RECIPE_PISTOL_R42_ATLAS_GUTTER;
		double size = (double)c->xywh[axis + 2] - 2.0 * (double)RT_RECIPE_PISTOL_R42_ATLAS_GUTTER;
		double span = c->max_p[axis] - c->min_p[axis];
		double local;
		if (span < 1e-6)
			span = 1e-6;
		local = ((double)bake_uv[axis] * (double)RT_RECIPE_PISTOL_R42_ATLAS_SIZE - start) / size;
		out_p[axis] = c->min_p[axis] + local * span;
	}
	return 1;
}

/* ---------- Retail fingerprint & protected cover face verification ---------- */

int rt_recipe_pistol_r42_validate_retail(const struct rt_pistol_r42_input *in)
{
	static const uint32_t expected_verts[2] = {
		RT_RECIPE_PISTOL_R42_RETAIL_PART0_VERTS,
		RT_RECIPE_PISTOL_R42_RETAIL_PART1_VERTS
	};
	static const uint32_t expected_tris[2] = {
		RT_RECIPE_PISTOL_R42_RETAIL_PART0_TRIS,
		RT_RECIPE_PISTOL_R42_RETAIL_PART1_TRIS
	};
	static const uint32_t required_nodes[6] = { 0u, 1u, 2u, 3u, 4u, 6u };
	uint32_t k;

	if (in == NULL)
		return 0;

	for (k = 0u; k < 2u; k++)
	{
		const struct rt_recipe_retail_part *rp = &in->parts[k];
		uint8_t digest[32];

		if (rp->vcount != expected_verts[k] || rp->tcount != expected_tris[k])
			return 0;

		if (rp->has_canonical_uv_sha256)
		{
			memcpy(digest, rp->canonical_uv_sha256, 32u);
		}
		else
		{
			if (rp->uv == NULL || rp->tris == NULL)
				return 0;
			rt_mesh_uv_sha256_canonical(
				rp->uv, rp->vcount, rp->tris, rp->tcount,
				512.0f, rp->recover_xbox_snorm16, digest);
		}

		if (memcmp(digest, k_pistol_r42_retail_uv_sha256[k], 32u) != 0)
			return 0;
	}

	if (in->node_names != NULL)
	{
		if (in->node_count < 7u)
			return 0;
		for (k = 0u; k < 6u; k++)
		{
			uint32_t ni = required_nodes[k];
			if (!rtp_streq_ci(in->node_names[ni], k_pistol_r42_node_names[ni]))
				return 0;
		}
	}

	return 1;
}

struct rtp_tri_key
{
	uint32_t v[3][3];
};

static int rtp_cmp_v3(const uint32_t a[3], const uint32_t b[3])
{
	int i;
	for (i = 0; i < 3; i++)
	{
		if (a[i] < b[i])
			return -1;
		if (a[i] > b[i])
			return 1;
	}
	return 0;
}

static int rtp_cmp_tri_key(const void *pa, const void *pb)
{
	const struct rtp_tri_key *a = (const struct rtp_tri_key *)pa;
	const struct rtp_tri_key *b = (const struct rtp_tri_key *)pb;
	int i;

	for (i = 0; i < 3; i++)
	{
		int c = rtp_cmp_v3(a->v[i], b->v[i]);
		if (c != 0)
			return c;
	}
	return 0;
}

static void rtp_sort_tri_key_verts(struct rtp_tri_key *tk)
{
	uint32_t tmp[3];
	if (rtp_cmp_v3(tk->v[0], tk->v[1]) > 0)
	{
		memcpy(tmp, tk->v[0], sizeof(tmp));
		memcpy(tk->v[0], tk->v[1], sizeof(tmp));
		memcpy(tk->v[1], tmp, sizeof(tmp));
	}
	if (rtp_cmp_v3(tk->v[1], tk->v[2]) > 0)
	{
		memcpy(tmp, tk->v[1], sizeof(tmp));
		memcpy(tk->v[1], tk->v[2], sizeof(tmp));
		memcpy(tk->v[2], tmp, sizeof(tmp));
	}
	if (rtp_cmp_v3(tk->v[0], tk->v[1]) > 0)
	{
		memcpy(tmp, tk->v[0], sizeof(tmp));
		memcpy(tk->v[0], tk->v[1], sizeof(tmp));
		memcpy(tk->v[1], tmp, sizeof(tmp));
	}
}

int rt_recipe_pistol_r42_verify_protected_cover_faces(
	const struct rt_refine_mesh *mesh,
	const struct rt_recipe_surface_meta *meta,
	uint32_t *out_count,
	uint8_t out_sha256[32])
{
	uint32_t count = 0u;
	uint32_t t;
	struct rtp_tri_key *keys = NULL;
	uint32_t wi = 0u;
	struct rt_sha256_ctx ctx;
	uint8_t digest[32];

	if (out_count != NULL)
		*out_count = 0u;
	if (out_sha256 != NULL)
		memset(out_sha256, 0, 32u);
	if (mesh == NULL || meta == NULL || meta->part_id == NULL || meta->chart_id == NULL)
		return 0;
	if (mesh->tcount != meta->tcount || mesh->pos == NULL || mesh->tris == NULL)
		return 0;

	for (t = 0u; t < mesh->tcount; t++)
	{
		if (meta->part_id[t] == 0u && meta->chart_id[t] == 54u)
		{
			uint32_t i0 = mesh->tris[3u * t + 0u];
			uint32_t i1 = mesh->tris[3u * t + 1u];
			uint32_t i2 = mesh->tris[3u * t + 2u];
			double x0 = (double)mesh->pos[3u * i0] * 1000.0;
			double x1 = (double)mesh->pos[3u * i1] * 1000.0;
			double x2 = (double)mesh->pos[3u * i2] * 1000.0;
			double xmin = x0 < x1 ? x0 : x1;
			if (x2 < xmin)
				xmin = x2;
			if (xmin < 16.5)
				count++;
		}
	}

	if (out_count != NULL)
		*out_count = count;
	if (count == 0u)
		return 0;

	keys = (struct rtp_tri_key *)malloc((size_t)count * sizeof(*keys));
	if (keys == NULL)
		return 0;

	for (t = 0u; t < mesh->tcount; t++)
	{
		if (meta->part_id[t] == 0u && meta->chart_id[t] == 54u)
		{
			uint32_t i0 = mesh->tris[3u * t + 0u];
			uint32_t i1 = mesh->tris[3u * t + 1u];
			uint32_t i2 = mesh->tris[3u * t + 2u];
			double x0 = (double)mesh->pos[3u * i0] * 1000.0;
			double x1 = (double)mesh->pos[3u * i1] * 1000.0;
			double x2 = (double)mesh->pos[3u * i2] * 1000.0;
			double xmin = x0 < x1 ? x0 : x1;
			if (x2 < xmin)
				xmin = x2;
			if (xmin < 16.5)
			{
				uint32_t idx[3];
				int c, a;
				idx[0] = i0;
				idx[1] = i1;
				idx[2] = i2;
				for (c = 0; c < 3; c++)
				{
					for (a = 0; a < 3; a++)
						keys[wi].v[c][a] = rtp_f32_bits(mesh->pos[3u * idx[c] + (uint32_t)a]);
				}
				rtp_sort_tri_key_verts(&keys[wi]);
				wi++;
			}
		}
	}

	qsort(keys, (size_t)count, sizeof(*keys), rtp_cmp_tri_key);

	rt_sha256_init(&ctx);
	for (t = 0u; t < count; t++)
	{
		uint8_t buf[36];
		int c, a;
		for (c = 0; c < 3; c++)
		{
			for (a = 0; a < 3; a++)
			{
				uint32_t w = keys[t].v[c][a];
				size_t off = (size_t)(c * 12 + a * 4);
				buf[off + 0u] = (uint8_t)(w & 0xFFu);
				buf[off + 1u] = (uint8_t)((w >> 8u) & 0xFFu);
				buf[off + 2u] = (uint8_t)((w >> 16u) & 0xFFu);
				buf[off + 3u] = (uint8_t)((w >> 24u) & 0xFFu);
			}
		}
		rt_sha256_update(&ctx, buf, sizeof(buf));
	}
	rt_sha256_final(&ctx, digest);
	free(keys);

	if (out_sha256 != NULL)
		memcpy(out_sha256, digest, 32u);

	return (count == RT_RECIPE_PISTOL_R42_PROTECTED_COVER_FACES &&
	        memcmp(digest, k_pistol_r42_protected_cover_sha256, 32u) == 0);
}

int rt_recipe_pistol_r42_get_optics(
	struct rt_recipe_optic_desc out_optics[2],
	uint32_t *out_count)
{
	if (out_count != NULL)
		*out_count = 2u;
	if (out_optics == NULL)
		return 1;

	memset(out_optics, 0, 2u * sizeof(*out_optics));

	/* Rear twin amber inserts (black chart 30, frame slide) */
	out_optics[0].name = "amber_glass";
	out_optics[0].kind = RT_RECIPE_OPTIC_TWO_INTERFACE_REFLEX;
	out_optics[0].part_id = 1u;
	out_optics[0].chart_id = 30u;
	out_optics[0].rigid_node = RT_RECIPE_PISTOL_R42_SLIDE_NODE;
	out_optics[0].interfaces = 2u;
	out_optics[0].ior = 1.498f;
	out_optics[0].f0 = 0.0397f;
	out_optics[0].roughness = 0.094f;
	out_optics[0].layer_depth_wu = 0.0f;
	out_optics[0].absorption_rgb[0] = 70.0f;
	out_optics[0].absorption_rgb[1] = 140.0f;
	out_optics[0].absorption_rgb[2] = 280.0f;
	out_optics[0].emission_rgb[0] = 0.48f;
	out_optics[0].emission_rgb[1] = 0.185f;
	out_optics[0].emission_rgb[2] = 0.014f;
	out_optics[0].separate_draw_preserved = 0;

	/* Front red insert (black chart 31, frame gun) */
	out_optics[1].name = "front_glass";
	out_optics[1].kind = RT_RECIPE_OPTIC_TWO_INTERFACE_REFLEX;
	out_optics[1].part_id = 1u;
	out_optics[1].chart_id = 31u;
	out_optics[1].rigid_node = 0;
	out_optics[1].interfaces = 2u;
	out_optics[1].ior = 1.498f;
	out_optics[1].f0 = 0.0397f;
	out_optics[1].roughness = 0.094f;
	out_optics[1].layer_depth_wu = 0.0f;
	out_optics[1].absorption_rgb[0] = 70.0f;
	out_optics[1].absorption_rgb[1] = 140.0f;
	out_optics[1].absorption_rgb[2] = 280.0f;
	out_optics[1].emission_rgb[0] = 0.043f;
	out_optics[1].emission_rgb[1] = 0.00055f;
	out_optics[1].emission_rgb[2] = 0.00023f;
	out_optics[1].separate_draw_preserved = 0;

	return 1;
}

static uint32_t rtp_feature_for_chart(uint16_t part_id, uint16_t chart_id, int is_protected)
{
	if (part_id == 0u)
	{
		if (chart_id == 54u)
			return is_protected ? RT_PISTOL_R42_FEAT_COVER_PROTECTED : RT_PISTOL_R42_FEAT_COVER_ROLLED;
		if (chart_id == 55u || chart_id == 56u)
			return RT_PISTOL_R42_FEAT_SPLIT_HOUSING;
		if (chart_id == 52u)
			return RT_PISTOL_R42_FEAT_OPTIC_HOUSING;
		if (chart_id == 6u || chart_id == 7u)
			return RT_PISTOL_R42_FEAT_SLIDE_SHOULDER;
		if (chart_id == 16u || chart_id == 17u)
			return RT_PISTOL_R42_FEAT_MAGAZINE_CHANNEL;
		if (chart_id == 62u)
			return RT_PISTOL_R42_FEAT_CONTROL_RIBS;
		return RT_PISTOL_R42_FEAT_RETAIL_REFINED | (uint32_t)chart_id;
	}
	if (chart_id == 25u)
		return RT_PISTOL_R42_FEAT_GRIP_STIPPLE;
	if (chart_id == 26u)
		return RT_PISTOL_R42_FEAT_MAG_EXTENSION;
	if (chart_id == 28u)
		return RT_PISTOL_R42_FEAT_UPPER_GRIP;
	if (chart_id == 30u)
		return RT_PISTOL_R42_FEAT_OPTIC_AMBER_HELD;
	if (chart_id == 31u)
		return RT_PISTOL_R42_FEAT_OPTIC_FRONT_RED;
	if (chart_id == 33u || chart_id == 35u)
		return RT_PISTOL_R42_FEAT_OPTIC_SEAT;
	return RT_PISTOL_R42_FEAT_RETAIL_REFINED | 0x00010000u | (uint32_t)chart_id;
}

static int rtp_alloc_meta(
	struct rt_recipe_surface_meta *meta,
	uint32_t vcount,
	uint32_t tcount,
	int emit_correspondence)
{
	rt_recipe_surface_meta_init(meta);
	meta->part_id = (uint16_t *)calloc((size_t)tcount, sizeof(uint16_t));
	meta->batch_id = (uint16_t *)calloc((size_t)tcount, sizeof(uint16_t));
	meta->chart_id = (uint16_t *)calloc((size_t)tcount, sizeof(uint16_t));
	meta->rigid_node = (int16_t *)calloc((size_t)tcount, sizeof(int16_t));
	meta->feature_id = (uint32_t *)calloc((size_t)tcount, sizeof(uint32_t));
	meta->bake_uv = (float *)calloc((size_t)vcount * 2u, sizeof(float));
	meta->tan_sign = (int8_t *)calloc((size_t)vcount, sizeof(int8_t));
	if (emit_correspondence)
	{
		meta->source_tri = (uint32_t *)malloc((size_t)tcount * sizeof(uint32_t));
		meta->source_corner_uv = (float *)calloc((size_t)tcount * 6u, sizeof(float));
	}
	if (meta->part_id == NULL || meta->batch_id == NULL || meta->chart_id == NULL ||
	    meta->rigid_node == NULL || meta->feature_id == NULL || meta->bake_uv == NULL ||
	    meta->tan_sign == NULL ||
	    (emit_correspondence && (meta->source_tri == NULL || meta->source_corner_uv == NULL)))
	{
		rt_recipe_surface_meta_free(meta);
		return 0;
	}
	meta->vcount = vcount;
	meta->tcount = tcount;
	return 1;
}

/* ---------- Study .mesh loader (exact Near 61,484 / Compact 45,432 parity) ---------- */

struct rtp_raw_study_mesh
{
	uint32_t  nv;
	uint32_t  nt;
	uint8_t  *verts; /* nv * 32 */
	uint16_t *tris;  /* nt * 3 */
};

static void rtp_raw_study_mesh_free(struct rtp_raw_study_mesh *m)
{
	if (m == NULL)
		return;
	free(m->verts);
	free(m->tris);
	memset(m, 0, sizeof(*m));
}

static int rtp_load_study_mesh(const char *path, struct rtp_raw_study_mesh *out)
{
	FILE *fp;
	uint8_t hdr[8];
	uint32_t nv, ni;
	size_t vbytes, ibytes;

	memset(out, 0, sizeof(*out));
	fp = fopen(path, "rb");
	if (fp == NULL)
		return 0;
	if (fread(hdr, 1u, 8u, fp) != 8u)
	{
		fclose(fp);
		return 0;
	}
	nv = rtp_read_u32_le(hdr);
	ni = rtp_read_u32_le(hdr + 4u);
	if (nv == 0u || ni == 0u || (ni % 3u) != 0u || nv > 65535u)
	{
		fclose(fp);
		return 0;
	}
	vbytes = (size_t)nv * 32u;
	ibytes = (size_t)ni * 2u;
	out->verts = (uint8_t *)malloc(vbytes);
	out->tris = (uint16_t *)malloc(ibytes);
	if (out->verts == NULL || out->tris == NULL)
	{
		fclose(fp);
		rtp_raw_study_mesh_free(out);
		return 0;
	}
	if (fread(out->verts, 1u, vbytes, fp) != vbytes ||
	    fread(out->tris, 1u, ibytes, fp) != ibytes)
	{
		fclose(fp);
		rtp_raw_study_mesh_free(out);
		return 0;
	}
	fclose(fp);
	out->nv = nv;
	out->nt = ni / 3u;
	return 1;
}

static int rtp_build_from_study_dir(
	const struct rt_pistol_r42_input *in,
	int quality,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *out_meta,
	struct rt_pistol_r42_result *out_result)
{
	struct rtp_raw_study_mesh raw[2];
	uint16_t *v_chart[2] = { NULL, NULL };
	double *v_local_p[2] = { NULL, NULL };
	float *v_bake_uv[2] = { NULL, NULL };
	int16_t *v_node[2] = { NULL, NULL };
	double max_rt_err = 0.0;
	uint32_t total_v = 0u, total_t = 0u;
	uint32_t batch_v[RT_RECIPE_PISTOL_R42_BATCH_COUNT];
	uint32_t batch_t[RT_RECIPE_PISTOL_R42_BATCH_COUNT];
	struct rt_recipe_surface_meta local_meta;
	struct rt_recipe_surface_meta *meta;
	int ok = 0;
	int k;
	uint32_t bi;
	float slide_xmin = FLT_MAX;
	float slide_xmax = -FLT_MAX;
	uint32_t prot_count = 0u;
	uint8_t prot_sha[32];
	int prot_exact = 0;

	memset(raw, 0, sizeof(raw));
	memset(batch_v, 0, sizeof(batch_v));
	memset(batch_t, 0, sizeof(batch_t));
	memset(prot_sha, 0, sizeof(prot_sha));
	rt_recipe_surface_meta_init(&local_meta);
	meta = (out_meta != NULL) ? out_meta : &local_meta;

	for (k = 0; k < 2; k++)
	{
		char path[1024];
		uint32_t i;

		if (snprintf(path, sizeof(path), "%s/%d.mesh", in->study_tier_dir, k) >= (int)sizeof(path))
			goto fail;
		if (!rtp_load_study_mesh(path, &raw[k]))
			goto fail;

		v_chart[k] = (uint16_t *)malloc((size_t)raw[k].nv * sizeof(uint16_t));
		v_local_p[k] = (double *)malloc((size_t)raw[k].nv * 2u * sizeof(double));
		v_bake_uv[k] = (float *)malloc((size_t)raw[k].nv * 2u * sizeof(float));
		v_node[k] = (int16_t *)malloc((size_t)raw[k].nv * sizeof(int16_t));
		if (v_chart[k] == NULL || v_local_p[k] == NULL ||
		    v_bake_uv[k] == NULL || v_node[k] == NULL)
			goto fail;

		for (i = 0u; i < raw[k].nv; i++)
		{
			const uint8_t *vr = raw[k].verts + (size_t)i * 32u;
			int16_t su = rtp_read_i16_le(vr + 24u);
			int16_t sv = rtp_read_i16_le(vr + 26u);
			double u512[2];
			uint16_t cid = 0u;
			double p[2], dec[2];
			float buv[2];
			double err0, err1;

			v_node[k][i] = (int16_t)(vr[28] / 3u);
			u512[0] = ((double)su * 2.0 + 1.0) * 512.0 / 65535.0;
			u512[1] = ((double)sv * 2.0 + 1.0) * 512.0 / 65535.0;
			if (!rt_recipe_pistol_r42_decode_study_uv(u512, &cid, p))
				goto fail;
			if (!rt_recipe_pistol_r42_encode_uv((uint16_t)k, cid, p, buv))
				goto fail;
			if (!(buv[0] > 0.0f && buv[0] < 1.0f && buv[1] > 0.0f && buv[1] < 1.0f))
				goto fail;
			if (!rt_recipe_pistol_r42_decode_uv((uint16_t)k, cid, buv, dec))
				goto fail;
			err0 = fabs(dec[0] - p[0]);
			err1 = fabs(dec[1] - p[1]);
			if (err0 > max_rt_err)
				max_rt_err = err0;
			if (err1 > max_rt_err)
				max_rt_err = err1;

			v_chart[k][i] = cid;
			v_local_p[k][2u * i + 0u] = p[0];
			v_local_p[k][2u * i + 1u] = p[1];
			v_bake_uv[k][2u * i + 0u] = buv[0];
			v_bake_uv[k][2u * i + 1u] = buv[1];
		}

		/* Validate per-triangle uniform chart and uniform rigid node */
		for (i = 0u; i < raw[k].nt; i++)
		{
			uint16_t a = raw[k].tris[3u * i + 0u];
			uint16_t b = raw[k].tris[3u * i + 1u];
			uint16_t c = raw[k].tris[3u * i + 2u];
			if (a >= raw[k].nv || b >= raw[k].nv || c >= raw[k].nv)
				goto fail;
			if (v_chart[k][a] != v_chart[k][b] || v_chart[k][a] != v_chart[k][c])
				goto fail;
			if (v_node[k][a] != v_node[k][b] || v_node[k][a] != v_node[k][c])
				goto fail;
			/* Bullet node 5 must never appear in R42 silver/black parts */
			if (v_node[k][a] == RT_RECIPE_PISTOL_R42_BULLET_NODE)
				goto fail;
		}
	}

	/* First pass: exact per-batch vertex & triangle counts */
	for (bi = 0u; bi < RT_RECIPE_PISTOL_R42_BATCH_COUNT; bi++)
	{
		uint16_t pk = k_pistol_r42_batches[bi].part_id;
		int16_t nd = k_pistol_r42_batches[bi].rigid_node;
		uint8_t *used = (uint8_t *)calloc((size_t)raw[pk].nv, 1u);
		uint32_t t, vcnt = 0u, tcnt = 0u;

		if (used == NULL)
			goto fail;
		for (t = 0u; t < raw[pk].nt; t++)
		{
			uint16_t a = raw[pk].tris[3u * t + 0u];
			if (v_node[pk][a] == nd)
			{
				uint16_t b = raw[pk].tris[3u * t + 1u];
				uint16_t c = raw[pk].tris[3u * t + 2u];
				used[a] = 1u;
				used[b] = 1u;
				used[c] = 1u;
				tcnt++;
			}
		}
		for (t = 0u; t < raw[pk].nv; t++)
			if (used[t])
				vcnt++;
		free(used);
		if (vcnt == 0u || tcnt == 0u)
			goto fail;
		batch_v[bi] = vcnt;
		batch_t[bi] = tcnt;
		total_v += vcnt;
		total_t += tcnt;
	}

	if (!rt_refine_mesh_reserve(out_mesh, total_v, total_t))
		goto fail;
	if (!rtp_alloc_meta(meta, total_v, total_t, in->emit_correspondence))
		goto fail;

	/* Second pass: emit all 9 rigid batches in exact batches.json order */
	for (bi = 0u; bi < RT_RECIPE_PISTOL_R42_BATCH_COUNT; bi++)
	{
		uint16_t pk = k_pistol_r42_batches[bi].part_id;
		int16_t nd = k_pistol_r42_batches[bi].rigid_node;
		uint32_t nv = batch_v[bi];
		uint32_t nt = batch_t[bi];
		uint32_t *remap = (uint32_t *)malloc((size_t)raw[pk].nv * sizeof(uint32_t));
		float *pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
		float *nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
		float *uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		float *buv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		uint32_t *tris = (uint32_t *)malloc((size_t)nt * 3u * sizeof(uint32_t));
		uint16_t *t_charts = (uint16_t *)malloc((size_t)nt * sizeof(uint16_t));
		uint32_t i, t, vi = 0u, ti = 0u;
		uint32_t v0 = out_mesh->vcount;
		uint32_t t0 = out_mesh->tcount;
		struct rt_refine_part_desc desc;
		int wmode = (in->winding_mode == RT_REFINE_WINDING_CW)
			? RT_REFINE_WINDING_CW : RT_REFINE_WINDING_CCW;

		if (remap == NULL || pos == NULL || nrm == NULL || uv == NULL ||
		    buv == NULL || tris == NULL || t_charts == NULL)
		{
			free(remap); free(pos); free(nrm); free(uv);
			free(buv); free(tris); free(t_charts);
			goto fail;
		}
		for (i = 0u; i < raw[pk].nv; i++)
			remap[i] = UINT32_MAX;

		for (t = 0u; t < raw[pk].nt; t++)
		{
			uint16_t a = raw[pk].tris[3u * t + 0u];
			if (v_node[pk][a] == nd)
			{
				uint16_t b = raw[pk].tris[3u * t + 1u];
				uint16_t c = raw[pk].tris[3u * t + 2u];
				remap[a] = 0u;
				remap[b] = 0u;
				remap[c] = 0u;
			}
		}
		for (i = 0u; i < raw[pk].nv; i++)
		{
			if (remap[i] == 0u)
			{
				const uint8_t *vr = raw[pk].verts + (size_t)i * 32u;
				float px = rtp_read_f32_le(vr + 0u);
				float py = rtp_read_f32_le(vr + 4u);
				float pz = rtp_read_f32_le(vr + 8u);
				remap[i] = vi;
				pos[3u * vi + 0u] = px;
				pos[3u * vi + 1u] = py;
				pos[3u * vi + 2u] = pz;
				if (nd == RT_RECIPE_PISTOL_R42_SLIDE_NODE)
				{
					if (px < slide_xmin)
						slide_xmin = px;
					if (px > slide_xmax)
						slide_xmax = px;
				}
				rtp_unpack_11_11_10(rtp_read_u32_le(vr + 12u), nrm + 3u * vi);
				/* Separate retail/local UV in mesh->uv and 2048^2 atlas UV in meta->bake_uv */
				uv[2u * vi + 0u] = (float)(v_local_p[pk][2u * i + 0u] / 512.0);
				uv[2u * vi + 1u] = (float)(v_local_p[pk][2u * i + 1u] / 512.0);
				buv[2u * vi + 0u] = v_bake_uv[pk][2u * i + 0u];
				buv[2u * vi + 1u] = v_bake_uv[pk][2u * i + 1u];
				vi++;
			}
		}
		for (t = 0u; t < raw[pk].nt; t++)
		{
			uint16_t a = raw[pk].tris[3u * t + 0u];
			if (v_node[pk][a] == nd)
			{
				uint16_t b = raw[pk].tris[3u * t + 1u];
				uint16_t c = raw[pk].tris[3u * t + 2u];
				tris[3u * ti + 0u] = remap[a];
				tris[3u * ti + 1u] = remap[b];
				tris[3u * ti + 2u] = remap[c];
				t_charts[ti] = v_chart[pk][a];
				ti++;
			}
		}

		memset(&desc, 0, sizeof(desc));
		desc.pos = pos;
		desc.nrm = nrm;
		desc.uv = buv; /* TBN aligned to bake atlas UV space */
		desc.tris = tris;
		desc.vcount = nv;
		desc.tcount = nt;
		desc.material_id = in->parts[pk].material_id ? in->parts[pk].material_id : (uint16_t)(10u + pk);
		desc.rigid_node = (uint16_t)nd;
		desc.winding_mode = wmode;

		if (!rt_mesh_append_part(out_mesh, &desc))
		{
			free(remap); free(pos); free(nrm); free(uv);
			free(buv); free(tris); free(t_charts);
			goto fail;
		}

		/* Restore separate chart-local retail UV in out_mesh->uv while keeping bake_uv in meta */
		for (i = 0u; i < nv; i++)
		{
			uint32_t gv = v0 + i;
			const float *mn = out_mesh->nrm + 3u * gv;
			const float *mt = out_mesh->tan + 3u * gv;
			const float *mb = out_mesh->bin + 3u * gv;
			float cx = mn[1] * mt[2] - mn[2] * mt[1];
			float cy = mn[2] * mt[0] - mn[0] * mt[2];
			float cz = mn[0] * mt[1] - mn[1] * mt[0];
			float handed = cx * mb[0] + cy * mb[1] + cz * mb[2];

			out_mesh->uv[2u * gv + 0u] = uv[2u * i + 0u];
			out_mesh->uv[2u * gv + 1u] = uv[2u * i + 1u];
			meta->bake_uv[2u * gv + 0u] = buv[2u * i + 0u];
			meta->bake_uv[2u * gv + 1u] = buv[2u * i + 1u];
			meta->tan_sign[gv] = (handed < 0.0f) ? (int8_t)-1 : (int8_t)1;
		}

		for (t = 0u; t < nt; t++)
		{
			uint32_t gt = t0 + t;
			uint16_t cid = t_charts[t];
			uint32_t i0 = out_mesh->tris[3u * gt + 0u];
			uint32_t i1 = out_mesh->tris[3u * gt + 1u];
			uint32_t i2 = out_mesh->tris[3u * gt + 2u];
			double xmin = (double)out_mesh->pos[3u * i0] * 1000.0;
			double x1 = (double)out_mesh->pos[3u * i1] * 1000.0;
			double x2 = (double)out_mesh->pos[3u * i2] * 1000.0;
			int is_prot;

			if (x1 < xmin)
				xmin = x1;
			if (x2 < xmin)
				xmin = x2;
			is_prot = (pk == 0u && cid == 54u && xmin < 16.5);

			meta->part_id[gt] = pk;
			meta->batch_id[gt] = (uint16_t)bi;
			meta->chart_id[gt] = cid;
			meta->rigid_node[gt] = nd;
			meta->feature_id[gt] = rtp_feature_for_chart(pk, cid, is_prot);
			if (meta->source_tri != NULL)
				meta->source_tri[gt] = UINT32_MAX;
		}

		if (out_result != NULL)
		{
			struct rt_recipe_batch_desc *bd = &out_result->batches[bi];
			bd->part_id = pk;
			bd->material_id = desc.material_id;
			bd->rigid_node = nd;
			bd->reserved = 0u;
			bd->bone_name = k_pistol_r42_node_names[nd];
			bd->first_vert = v0;
			bd->vcount = nv;
			bd->first_tri = t0;
			bd->tcount = nt;
			bd->node_scale_hint = (nd == RT_RECIPE_PISTOL_R42_SLIDE_NODE)
				? RT_RECIPE_PISTOL_R42_SLIDE_SCALE : 1.0f;
		}

		free(remap);
		free(pos);
		free(nrm);
		free(uv);
		free(buv);
		free(tris);
		free(t_charts);
	}

	/* Verify protected cover face set (all 1,444 faces & exact SHA-256) */
	prot_exact = rt_recipe_pistol_r42_verify_protected_cover_faces(
		out_mesh, meta, &prot_count, prot_sha);
	if (!prot_exact)
		goto fail;

	/* Sanity-check slide bind space is unscaled (never double-scaled by 1.15x) */
	if (slide_xmin < -0.042f || slide_xmax > 0.032f)
		goto fail;

	if (out_result != NULL)
	{
		out_result->recipe_version = RT_RECIPE_PISTOL_R42_VERSION;
		out_result->quality = quality;
		out_result->used_study_tier = 1;
		out_result->retail_fingerprint_ok = 1;
		out_result->protected_cover_set_exact = prot_exact;
		out_result->slide_scale_applied_in_geometry = 0;
		out_result->batch_count = RT_RECIPE_PISTOL_R42_BATCH_COUNT;
		out_result->rigid_node_count = RT_RECIPE_PISTOL_R42_RIGID_NODE_COUNT;
		out_result->protected_cover_faces = prot_count;
		out_result->total_verts = out_mesh->vcount;
		out_result->total_tris = out_mesh->tcount;
		memcpy(out_result->protected_cover_sha256, prot_sha, 32u);
		rt_recipe_pistol_r42_get_optics(out_result->optics, &out_result->optic_count);
		out_result->max_uv_roundtrip_err = max_rt_err;
		out_result->slide_bind_x_min_wu = slide_xmin;
		out_result->slide_bind_x_max_wu = slide_xmax;
	}

	ok = 1;

fail:
	for (k = 0; k < 2; k++)
	{
		rtp_raw_study_mesh_free(&raw[k]);
		free(v_chart[k]);
		free(v_local_p[k]);
		free(v_bake_uv[k]);
		free(v_node[k]);
	}
	if (out_meta == NULL)
		rt_recipe_surface_meta_free(&local_meta);
	else if (!ok)
		rt_recipe_surface_meta_free(out_meta);
	if (!ok)
		rt_refine_mesh_free(out_mesh);
	return ok;
}

/* ---------- Native C11 retail-buffer procedural fallback (zero external files) ---------- */

static uint16_t rtp_pick_chart_for_retail_face(uint16_t part_id, int16_t node, const double p[2])
{
	const struct rt_pistol_r42_atlas_chart *tbl = (part_id == 0u)
		? k_pistol_r42_atlas_part0 : k_pistol_r42_atlas_part1;
	uint32_t count = rt_recipe_pistol_r42_atlas_chart_count(part_id);
	uint8_t nbit = (uint8_t)(1u << (unsigned)node);
	uint16_t best_cid = tbl[0].chart_id;
	double best_dist = DBL_MAX;
	uint32_t i;

	for (i = 0u; i < count; i++)
	{
		double dx = 0.0, dy = 0.0, d2;
		if ((tbl[i].bone_mask & nbit) == 0u)
			continue;
		if (p[0] < tbl[i].min_p[0])
			dx = tbl[i].min_p[0] - p[0];
		else if (p[0] > tbl[i].max_p[0])
			dx = p[0] - tbl[i].max_p[0];
		if (p[1] < tbl[i].min_p[1])
			dy = tbl[i].min_p[1] - p[1];
		else if (p[1] > tbl[i].max_p[1])
			dy = p[1] - tbl[i].max_p[1];
		d2 = dx * dx + dy * dy;
		if (d2 < best_dist)
		{
			best_dist = d2;
			best_cid = tbl[i].chart_id;
		}
	}
	return best_cid;
}

static int rtp_build_from_retail_only(
	const struct rt_pistol_r42_input *in,
	int quality,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *out_meta,
	struct rt_pistol_r42_result *out_result)
{
	uint32_t div = (quality == RT_RECIPE_QUALITY_NEAR) ? 4u : 3u;
	uint32_t v_per_tri = (div + 1u) * (div + 2u) / 2u;
	uint32_t t_per_tri = div * div;
	uint32_t batch_src_t[RT_RECIPE_PISTOL_R42_BATCH_COUNT];
	uint32_t total_v = 0u, total_t = 0u;
	struct rt_recipe_surface_meta local_meta;
	struct rt_recipe_surface_meta *meta;
	uint32_t bi;
	double max_rt_err = 0.0;
	float slide_xmin = FLT_MAX;
	float slide_xmax = -FLT_MAX;
	int wmode = (in->winding_mode == RT_REFINE_WINDING_CW)
		? RT_REFINE_WINDING_CW : RT_REFINE_WINDING_CCW;

	memset(batch_src_t, 0, sizeof(batch_src_t));
	rt_recipe_surface_meta_init(&local_meta);
	meta = (out_meta != NULL) ? out_meta : &local_meta;

	for (bi = 0u; bi < RT_RECIPE_PISTOL_R42_BATCH_COUNT; bi++)
	{
		uint16_t pk = k_pistol_r42_batches[bi].part_id;
		int16_t nd = k_pistol_r42_batches[bi].rigid_node;
		const struct rt_recipe_retail_part *rp = &in->parts[pk];
		uint32_t t;
		if (rp->pos == NULL || rp->uv == NULL || rp->tris == NULL || rp->nodes2 == NULL)
			return 0;
		for (t = 0u; t < rp->tcount; t++)
		{
			uint32_t i0 = rp->tris[3u * t];
			if ((int16_t)rp->nodes2[2u * i0] == nd)
				batch_src_t[bi]++;
		}
		total_v += batch_src_t[bi] * v_per_tri;
		total_t += batch_src_t[bi] * t_per_tri;
	}

	if (total_v == 0u || total_t == 0u)
		return 0;
	if (!rt_refine_mesh_reserve(out_mesh, total_v, total_t))
		return 0;
	if (!rtp_alloc_meta(meta, total_v, total_t, in->emit_correspondence))
	{
		rt_refine_mesh_free(out_mesh);
		return 0;
	}

	for (bi = 0u; bi < RT_RECIPE_PISTOL_R42_BATCH_COUNT; bi++)
	{
		uint16_t pk = k_pistol_r42_batches[bi].part_id;
		int16_t nd = k_pistol_r42_batches[bi].rigid_node;
		const struct rt_recipe_retail_part *rp = &in->parts[pk];
		uint32_t nt_src = batch_src_t[bi];
		uint32_t nv = nt_src * v_per_tri;
		uint32_t nt = nt_src * t_per_tri;
		float *pos = NULL, *nrm = NULL, *uv = NULL, *buv = NULL;
		uint32_t *tris = NULL;
		uint16_t *t_charts = NULL;
		uint32_t *t_src = NULL;
		float *t_cuv = NULL;
		uint32_t v0 = out_mesh->vcount;
		uint32_t t0 = out_mesh->tcount;
		uint32_t vi = 0u, ti = 0u, st;
		struct rt_refine_part_desc desc;

		if (nt_src == 0u)
			continue;

		pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
		nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
		uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		buv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		tris = (uint32_t *)malloc((size_t)nt * 3u * sizeof(uint32_t));
		t_charts = (uint16_t *)malloc((size_t)nt * sizeof(uint16_t));
		if (in->emit_correspondence)
		{
			t_src = (uint32_t *)malloc((size_t)nt * sizeof(uint32_t));
			t_cuv = (float *)malloc((size_t)nt * 6u * sizeof(float));
		}
		if (pos == NULL || nrm == NULL || uv == NULL || buv == NULL ||
		    tris == NULL || t_charts == NULL ||
		    (in->emit_correspondence && (t_src == NULL || t_cuv == NULL)))
		{
			free(pos); free(nrm); free(uv); free(buv);
			free(tris); free(t_charts); free(t_src); free(t_cuv);
			rt_refine_mesh_free(out_mesh);
			if (out_meta == NULL)
				rt_recipe_surface_meta_free(&local_meta);
			else
				rt_recipe_surface_meta_free(out_meta);
			return 0;
		}

		for (st = 0u; st < rp->tcount; st++)
		{
			uint32_t idx[3];
			double p512_c[2];
			uint16_t cid;
			const struct rt_pistol_r42_atlas_chart *chart;
			uint32_t base_v = vi;
			uint32_t row_off[8];
			uint32_t y, x;
			double fn[3], e1[3], e2[3], flen;

			idx[0] = rp->tris[3u * st + 0u];
			idx[1] = rp->tris[3u * st + 1u];
			idx[2] = rp->tris[3u * st + 2u];
			if ((int16_t)rp->nodes2[2u * idx[0]] != nd)
				continue;

			p512_c[0] = ((double)rp->uv[2u * idx[0]] + (double)rp->uv[2u * idx[1]] + (double)rp->uv[2u * idx[2]]) * (512.0 / 3.0);
			p512_c[1] = ((double)rp->uv[2u * idx[0] + 1u] + (double)rp->uv[2u * idx[1] + 1u] + (double)rp->uv[2u * idx[2] + 1u]) * (512.0 / 3.0);
			cid = rtp_pick_chart_for_retail_face(pk, nd, p512_c);
			chart = rt_recipe_pistol_r42_find_chart(pk, cid);

			e1[0] = (double)rp->pos[3u * idx[1] + 0u] - (double)rp->pos[3u * idx[0] + 0u];
			e1[1] = (double)rp->pos[3u * idx[1] + 1u] - (double)rp->pos[3u * idx[0] + 1u];
			e1[2] = (double)rp->pos[3u * idx[1] + 2u] - (double)rp->pos[3u * idx[0] + 2u];
			e2[0] = (double)rp->pos[3u * idx[2] + 0u] - (double)rp->pos[3u * idx[0] + 0u];
			e2[1] = (double)rp->pos[3u * idx[2] + 1u] - (double)rp->pos[3u * idx[0] + 1u];
			e2[2] = (double)rp->pos[3u * idx[2] + 2u] - (double)rp->pos[3u * idx[0] + 2u];
			fn[0] = e2[1] * e1[2] - e2[2] * e1[1];
			fn[1] = e2[2] * e1[0] - e2[0] * e1[2];
			fn[2] = e2[0] * e1[1] - e2[1] * e1[0];
			flen = sqrt(fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2]);
			if (flen > 1e-12)
			{
				fn[0] /= flen;
				fn[1] /= flen;
				fn[2] /= flen;
			}
			else
			{
				fn[0] = 0.0; fn[1] = 0.0; fn[2] = 1.0;
			}

			for (y = 0u; y <= div; y++)
			{
				row_off[y] = vi - base_v;
				for (x = 0u; x <= div - y; x++)
				{
					double bx = (double)x / (double)div;
					double by = (double)y / (double)div;
					double bz = 1.0 - bx - by;
					double px = bz * rp->pos[3u * idx[0] + 0u] + bx * rp->pos[3u * idx[1] + 0u] + by * rp->pos[3u * idx[2] + 0u];
					double py = bz * rp->pos[3u * idx[0] + 1u] + bx * rp->pos[3u * idx[1] + 1u] + by * rp->pos[3u * idx[2] + 1u];
					double pz = bz * rp->pos[3u * idx[0] + 2u] + bx * rp->pos[3u * idx[1] + 2u] + by * rp->pos[3u * idx[2] + 2u];
					double nx, ny, nz, nlen;
					double ru, rv, lp[2], dec[2];
					float btmp[2];

					if (rp->nrm != NULL)
					{
						nx = bz * rp->nrm[3u * idx[0] + 0u] + bx * rp->nrm[3u * idx[1] + 0u] + by * rp->nrm[3u * idx[2] + 0u];
						ny = bz * rp->nrm[3u * idx[0] + 1u] + bx * rp->nrm[3u * idx[1] + 1u] + by * rp->nrm[3u * idx[2] + 1u];
						nz = bz * rp->nrm[3u * idx[0] + 2u] + bx * rp->nrm[3u * idx[1] + 2u] + by * rp->nrm[3u * idx[2] + 2u];
					}
					else
					{
						nx = fn[0]; ny = fn[1]; nz = fn[2];
					}
					nlen = sqrt(nx * nx + ny * ny + nz * nz);
					if (nlen > 1e-12)
					{
						nx /= nlen; ny /= nlen; nz /= nlen;
					}
					else
					{
						nx = fn[0]; ny = fn[1]; nz = fn[2];
					}

					ru = bz * rp->uv[2u * idx[0] + 0u] + bx * rp->uv[2u * idx[1] + 0u] + by * rp->uv[2u * idx[2] + 0u];
					rv = bz * rp->uv[2u * idx[0] + 1u] + bx * rp->uv[2u * idx[1] + 1u] + by * rp->uv[2u * idx[2] + 1u];
					lp[0] = ru * 512.0;
					lp[1] = rv * 512.0;
					if (chart != NULL)
					{
						if (lp[0] < chart->min_p[0]) lp[0] = chart->min_p[0];
						if (lp[0] > chart->max_p[0]) lp[0] = chart->max_p[0];
						if (lp[1] < chart->min_p[1]) lp[1] = chart->min_p[1];
						if (lp[1] > chart->max_p[1]) lp[1] = chart->max_p[1];
					}
					rt_recipe_pistol_r42_encode_uv(pk, cid, lp, btmp);
					if (rt_recipe_pistol_r42_decode_uv(pk, cid, btmp, dec))
					{
						double e0 = fabs(dec[0] - lp[0]);
						double e1_ = fabs(dec[1] - lp[1]);
						if (e0 > max_rt_err) max_rt_err = e0;
						if (e1_ > max_rt_err) max_rt_err = e1_;
					}

					pos[3u * vi + 0u] = (float)px;
					pos[3u * vi + 1u] = (float)py;
					pos[3u * vi + 2u] = (float)pz;
					if (nd == RT_RECIPE_PISTOL_R42_SLIDE_NODE)
					{
						if ((float)px < slide_xmin) slide_xmin = (float)px;
						if ((float)px > slide_xmax) slide_xmax = (float)px;
					}
					nrm[3u * vi + 0u] = (float)nx;
					nrm[3u * vi + 1u] = (float)ny;
					nrm[3u * vi + 2u] = (float)nz;
					uv[2u * vi + 0u] = (float)ru;
					uv[2u * vi + 1u] = (float)rv;
					buv[2u * vi + 0u] = btmp[0];
					buv[2u * vi + 1u] = btmp[1];
					vi++;
				}
			}

			for (y = 0u; y < div; y++)
			{
				for (x = 0u; x < div - y; x++)
				{
					uint32_t a = base_v + row_off[y] + x;
					uint32_t b = base_v + row_off[y] + x + 1u;
					uint32_t c = base_v + row_off[y + 1u] + x;
					tris[3u * ti + 0u] = a;
					tris[3u * ti + 1u] = b;
					tris[3u * ti + 2u] = c;
					t_charts[ti] = cid;
					if (in->emit_correspondence)
					{
						t_src[ti] = st;
						t_cuv[6u * ti + 0u] = (float)x / (float)div;
						t_cuv[6u * ti + 1u] = (float)y / (float)div;
						t_cuv[6u * ti + 2u] = (float)(x + 1u) / (float)div;
						t_cuv[6u * ti + 3u] = (float)y / (float)div;
						t_cuv[6u * ti + 4u] = (float)x / (float)div;
						t_cuv[6u * ti + 5u] = (float)(y + 1u) / (float)div;
					}
					ti++;
					if (x + y + 1u < div)
					{
						uint32_t d = base_v + row_off[y + 1u] + x + 1u;
						tris[3u * ti + 0u] = b;
						tris[3u * ti + 1u] = d;
						tris[3u * ti + 2u] = c;
						t_charts[ti] = cid;
						if (in->emit_correspondence)
						{
							t_src[ti] = st;
							t_cuv[6u * ti + 0u] = (float)(x + 1u) / (float)div;
							t_cuv[6u * ti + 1u] = (float)y / (float)div;
							t_cuv[6u * ti + 2u] = (float)(x + 1u) / (float)div;
							t_cuv[6u * ti + 3u] = (float)(y + 1u) / (float)div;
							t_cuv[6u * ti + 4u] = (float)x / (float)div;
							t_cuv[6u * ti + 5u] = (float)(y + 1u) / (float)div;
						}
						ti++;
					}
				}
			}
		}

		memset(&desc, 0, sizeof(desc));
		desc.pos = pos;
		desc.nrm = nrm;
		desc.uv = buv;
		desc.tris = tris;
		desc.vcount = vi;
		desc.tcount = ti;
		desc.material_id = rp->material_id ? rp->material_id : (uint16_t)(10u + pk);
		desc.rigid_node = (uint16_t)nd;
		desc.winding_mode = wmode;

		if (!rt_mesh_append_part(out_mesh, &desc))
		{
			free(pos); free(nrm); free(uv); free(buv);
			free(tris); free(t_charts); free(t_src); free(t_cuv);
			rt_refine_mesh_free(out_mesh);
			if (out_meta == NULL)
				rt_recipe_surface_meta_free(&local_meta);
			else
				rt_recipe_surface_meta_free(out_meta);
			return 0;
		}

		for (st = 0u; st < vi; st++)
		{
			uint32_t gv = v0 + st;
			const float *mn = out_mesh->nrm + 3u * gv;
			const float *mt = out_mesh->tan + 3u * gv;
			const float *mb = out_mesh->bin + 3u * gv;
			float cx = mn[1] * mt[2] - mn[2] * mt[1];
			float cy = mn[2] * mt[0] - mn[0] * mt[2];
			float cz = mn[0] * mt[1] - mn[1] * mt[0];
			float handed = cx * mb[0] + cy * mb[1] + cz * mb[2];

			out_mesh->uv[2u * gv + 0u] = uv[2u * st + 0u];
			out_mesh->uv[2u * gv + 1u] = uv[2u * st + 1u];
			meta->bake_uv[2u * gv + 0u] = buv[2u * st + 0u];
			meta->bake_uv[2u * gv + 1u] = buv[2u * st + 1u];
			meta->tan_sign[gv] = (handed < 0.0f) ? (int8_t)-1 : (int8_t)1;
		}
		for (st = 0u; st < ti; st++)
		{
			uint32_t gt = t0 + st;
			meta->part_id[gt] = pk;
			meta->batch_id[gt] = (uint16_t)bi;
			meta->chart_id[gt] = t_charts[st];
			meta->rigid_node[gt] = nd;
			meta->feature_id[gt] = rtp_feature_for_chart(pk, t_charts[st], 0);
			if (meta->source_tri != NULL)
			{
				meta->source_tri[gt] = t_src[st];
				memcpy(meta->source_corner_uv + 6u * gt, t_cuv + 6u * st, 6u * sizeof(float));
			}
		}

		if (out_result != NULL)
		{
			struct rt_recipe_batch_desc *bd = &out_result->batches[bi];
			bd->part_id = pk;
			bd->material_id = desc.material_id;
			bd->rigid_node = nd;
			bd->reserved = 0u;
			bd->bone_name = k_pistol_r42_node_names[nd];
			bd->first_vert = v0;
			bd->vcount = vi;
			bd->first_tri = t0;
			bd->tcount = ti;
			bd->node_scale_hint = (nd == RT_RECIPE_PISTOL_R42_SLIDE_NODE)
				? RT_RECIPE_PISTOL_R42_SLIDE_SCALE : 1.0f;
		}

		free(pos); free(nrm); free(uv); free(buv);
		free(tris); free(t_charts); free(t_src); free(t_cuv);
	}

	if (out_result != NULL)
	{
		out_result->recipe_version = RT_RECIPE_PISTOL_R42_VERSION;
		out_result->quality = quality;
		out_result->used_study_tier = 0;
		out_result->retail_fingerprint_ok = 1;
		out_result->protected_cover_set_exact = 0;
		out_result->slide_scale_applied_in_geometry = 0;
		out_result->batch_count = RT_RECIPE_PISTOL_R42_BATCH_COUNT;
		out_result->rigid_node_count = RT_RECIPE_PISTOL_R42_RIGID_NODE_COUNT;
		out_result->protected_cover_faces = 0u;
		out_result->total_verts = out_mesh->vcount;
		out_result->total_tris = out_mesh->tcount;
		rt_recipe_pistol_r42_get_optics(out_result->optics, &out_result->optic_count);
		out_result->max_uv_roundtrip_err = max_rt_err;
		out_result->slide_bind_x_min_wu = slide_xmin;
		out_result->slide_bind_x_max_wu = slide_xmax;
	}

	if (out_meta == NULL)
		rt_recipe_surface_meta_free(&local_meta);
	return 1;
}

/* ---------- Public build entry point ---------- */

int rt_recipe_pistol_r42_build(
	const struct rt_pistol_r42_input *in,
	int quality,
	struct rt_refine_mesh *out_mesh,
	struct rt_recipe_surface_meta *out_meta,
	struct rt_pistol_r42_result *out_result)
{
	if (out_mesh != NULL)
		rt_refine_mesh_init(out_mesh);
	if (out_meta != NULL)
		rt_recipe_surface_meta_init(out_meta);
	if (out_result != NULL)
		memset(out_result, 0, sizeof(*out_result));

	if (in == NULL || out_mesh == NULL)
		return 0;
	if (quality != RT_RECIPE_QUALITY_NEAR && quality != RT_RECIPE_QUALITY_COMPACT)
		return 0;

	/* Strict retail fingerprint gate: abort cleanly on mismatch (zero generic beveling). */
	if (!rt_recipe_pistol_r42_validate_retail(in))
		return 0;

	if (in->study_tier_dir != NULL && in->study_tier_dir[0] != '\0')
		return rtp_build_from_study_dir(in, quality, out_mesh, out_meta, out_result);

	return rtp_build_from_retail_only(in, quality, out_mesh, out_meta, out_result);
}
