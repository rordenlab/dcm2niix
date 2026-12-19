// #define myNoSave //do not save images to disk
#ifdef _MSC_VER
#include <direct.h>
#include <process.h> // _getpid
#define getpid _getpid
#define getcwd _getcwd
#define chdir _chrdir
#include "io.h"
// #include <math.h>
#define MiniZ
#else
#include <fcntl.h> // open, O_EXCL
#include <unistd.h>
#ifdef myDisableMiniZ
#undef MiniZ
#else
#define MiniZ
#endif
#endif

#if defined(__APPLE__) && defined(__MACH__)
#endif
#ifndef myDisableZLib
#ifdef MiniZ
#include "miniz.c" //single file clone of libz
#else
#include <zlib.h>
#endif
#else
#undef MiniZ
#endif
#include "nifti1_io_core.h"
#include "print.h"
#include "tinydir.h"
#ifndef USING_R
#include "nifti1.h"
#endif
#include "nii_dicom_batch.h"
#ifndef USING_R
#include "nii_foreign.h"
#endif
#include "nii_dicom.h"
#include "nii_ortho.h"
#include "reproin.h"
#include "cJSON.h" // physio/MRS JSON sidecars use cJSON regardless of JNIFTI
#include "cmrr_uuid.h"
#ifdef myEnableJNIFTI
#include "base64.h"
#endif
#ifdef myEnableZSTD
#include <zstd.h>
#endif
#include <ctype.h> //toupper
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h> //requires VS 2015 or later
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h> // clock_t, clock, CLOCKS_PER_SEC
#if defined(_WIN64) || defined(_WIN32)
#include <windows.h> //write to registry
#endif
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define kSliceTolerance 0.2

#if defined(_WIN64) || defined(_WIN32)
const char kPathSeparator = '\\';
const char kFileSep[2] = "\\";
#else
const char kPathSeparator = '/';
const char kFileSep[2] = "/";
#endif

#ifdef USING_R
#include "ImageList.h"

#undef isnan
#define isnan ISNAN

#undef isfinite
#define isfinite R_FINITE
#endif

#define newTilt

#ifdef USING_R

#ifndef max
#define max(a, b) (a > b ? a : b)
#endif

#ifndef min
#define min(a, b) (a < b ? a : b)
#endif

#else

#ifndef max
#define max(a, b) \
	({ __typeof__ (a) _a = (a); \
		__typeof__ (b) _b = (b); \
	_a > _b ? _a : _b; })
#endif

#ifndef min
#define min(a, b) \
	({ __typeof__ (a) _a = (a); \
		__typeof__ (b) _b = (b); \
	_a < _b ? _a : _b; })
#endif

#endif

#ifdef USING_DCM2NIIXFSWRAPPER
// create the struct to save nifti header, image data, TDICOMdata, & TDTI information.
// no .nii, .bval, .bvec are created.
MRIFSSTRUCT mrifsStruct;
std::vector<MRIFSSTRUCT> mrifsStruct_vector;
std::vector<std::vector<float>> autoscalefactor_vector; // autoscale factor for each slice

// retrieve autoscalefactor_vector
std::vector<std::vector<float>> *nii_getAutoScaleFactorVector() {
	return &autoscalefactor_vector;
}

// retrieve the struct
MRIFSSTRUCT *nii_getMrifsStruct() {
	return &mrifsStruct;
}

// free the memory used for the image and dti.
// dicomlst[] entries and the array itself are allocated with new[]
// (see line ~11431, ~13154), so they must be released with delete[],
// NOT free(). Fields are NULLed/zeroed after release so repeat calls
// are safe.
void nii_clrMrifsStruct() {
	free(mrifsStruct.imgM);
	mrifsStruct.imgM = NULL;
	free(mrifsStruct.tdti);
	mrifsStruct.tdti = NULL;
	free(mrifsStruct.dicomfile); // audit 2026-06-06 M5: dicomfile leaked here previously
	mrifsStruct.dicomfile = NULL;
	if (mrifsStruct.dicomlst != NULL) {
		for (int n = 0; n < mrifsStruct.nDcm; n++) {
			delete[] mrifsStruct.dicomlst[n];
			mrifsStruct.dicomlst[n] = NULL;
		}
		delete[] mrifsStruct.dicomlst;
		mrifsStruct.dicomlst = NULL;
	}
	mrifsStruct.nDcm = 0;
}

// retrieve the struct
std::vector<MRIFSSTRUCT> *nii_getMrifsStructVector() {
	return &mrifsStruct_vector;
}

// free the memory used for the image and dti for every retained item in
// the vector, then clear the vector. Three bugs in the previous version
// (caught in the 2026-06-06 audit): inner loop variable `n` shadowed the
// outer one (so vector indexing used a DICOM-file index), inner bound used
// the global `mrifsStruct.nDcm` instead of the vector item's own `nDcm`,
// and entries allocated with new[] were released via free() (UB in C++).
void nii_clrMrifsStructVector() {
	int nitem = mrifsStruct_vector.size();
	for (int i = 0; i < nitem; i++) {
		MRIFSSTRUCT &item = mrifsStruct_vector[i];
		free(item.imgM);
		item.imgM = NULL;
		free(item.tdti);
		item.tdti = NULL;
		free(item.dicomfile); // audit 2026-06-06 M5: dicomfile leaked here previously
		item.dicomfile = NULL;
		if (item.dicomlst != NULL) {
			for (int n = 0; n < item.nDcm; n++) {
				delete[] item.dicomlst[n];
				item.dicomlst[n] = NULL;
			}
			delete[] item.dicomlst;
			item.dicomlst = NULL;
		}
		item.nDcm = 0;
	}
	mrifsStruct_vector.clear();
}
#endif

bool isADCnotDTI(TDTI bvec) {				   // returns true if bval!=0 but all bvecs == 0 (Philips code for derived ADC image)
	return ((!isSameFloat(bvec.V[0], 0.0f)) && // not a B-0 image
			((isSameFloat(bvec.V[1], 0.0f)) && (isSameFloat(bvec.V[2], 0.0f)) && (isSameFloat(bvec.V[3], 0.0f))));
}

struct TDCMsort {
	uint64_t indx, img;
	uint32_t dimensionIndexValues[MAX_NUMBER_OF_DIMENSIONS];
};

struct TSearchList {
	unsigned long numItems, maxItems;
	char **str;
};

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

void dropFilenameFromPath(char *path) {
	const char *dirPath = strrchr(path, '/'); // UNIX
	if (dirPath == 0)
		dirPath = strrchr(path, '\\'); // Windows
	if (dirPath == NULL) {
		strcpy(path, "");
	} else
		path[dirPath - path] = 0; // please make sure there is enough space in TargetDirectory
	if (strlen(path) == 0) {	  // file name did not specify path, assume relative path and return current working directory
		// strcat (path,"."); //relative path - use cwd <- not sure if this works on Windows!
		char cwd[PATH_MAX];
		char *ok = getcwd(cwd, sizeof(cwd));
		if (ok != NULL)
			strcat(path, cwd);
	}
}

void dropTrailingFileSep(char *path) { //
	size_t len = strlen(path) - 1;
	if (len <= 0)
		return;
	if (path[len] == '/')
		path[len] = '\0';
	else if (path[len] == '\\')
		path[len] = '\0';
}

bool is_fileexists(const char *filename) {
	FILE *fp = NULL;
	if ((fp = fopen(filename, "r"))) {
		fclose(fp);
		return true;
	}
	return false;
}

#ifndef S_ISDIR
#define S_ISDIR(mode) (((mode) & S_IFMT) == S_IFDIR)
#endif

#ifndef S_ISREG
#define S_ISREG(mode) (((mode) & S_IFMT) == S_IFREG)
#endif

bool is_fileNotDir(const char *path) { // returns false if path is a folder; requires #include <sys/stat.h>
	struct stat buf;
	stat(path, &buf);
	return S_ISREG(buf.st_mode);
} // is_file()

bool is_exe(const char *path) { // requires #include <sys/stat.h>
	struct stat buf;
	if (stat(path, &buf) != 0)
		return false; // file does not eist
	if (!S_ISREG(buf.st_mode))
		return false; // not regular file, e.g. '..'
	return (buf.st_mode & 0111);
	// return (S_ISREG(buf.st_mode) && (buf.st_mode & 0111) );
} // is_exe()

#if defined(_WIN64) || defined(_WIN32)
// Windows does not support lstat
int is_dir(const char *pathname, int follow_link) {
	struct stat s;
	if ((NULL == pathname) || (0 == strlen(pathname)))
		return 0;
	int err = stat(pathname, &s);
	if (-1 == err)
		return 0; // does not exist
	else {
		if (S_ISDIR(s.st_mode)) {
			return 1; // it's a dir
		} else {
			return 0; // exists but is no dir
		}
	}
} // is_dir()
#else // if windows else Unix
int is_dir(const char *pathname, int follow_link) {
	struct stat s;
	int retval;
	if ((NULL == pathname) || (0 == strlen(pathname)))
		return 0; // does not exist
	retval = follow_link ? stat(pathname, &s) : lstat(pathname, &s);
	if ((-1 != retval) && (S_ISDIR(s.st_mode)))
		return 1; // it's a dir
	return 0;	  // exists but is no dir
} // is_dir()
#endif

void opts2Prefs(struct TDCMopts *opts, struct TDCMprefs *prefs) {
	setDefaultPrefs(prefs);
	prefs->isVerbose = opts->isVerbose;
	prefs->compressFlag = opts->compressFlag;
	prefs->isIgnoreTriggerTimes = opts->isIgnoreTriggerTimes;
	prefs->isKeepDirectionVaries = opts->isKeepDirectionVaries;
}

void geCorrectBvecs(struct TDICOMdata *d, int sliceDir, struct TDTI *vx, int isVerbose) {
	// 0018,1312 phase encoding is either in row or column direction
	// 0043,1039 (or 0043,a039). b value (as the first number in the string).
	// 0019,10bb (or 0019,a0bb). phase diffusion direction
	// 0019,10bc (or 0019,a0bc). frequency diffusion direction
	// 0019,10bd (or 0019,a0bd). slice diffusion direction
	// These directions are relative to freq,phase,slice, so although no
	// transformations are required, you need to check the direction of the
	// phase encoding. This is in DICOM message 0018,1312. If this has value
	// COL then if swap the x and y value and reverse the sign on the z value.
	// If the phase encoding is not COL, then just reverse the sign on the x value.
	if ((d->manufacturer != kMANUFACTURER_GE) && (d->manufacturer != kMANUFACTURER_CANON))
		return;
	if (d->isBVecWorldCoordinates)
		return; // Canon classic DICOMs use image space, enhanced use world space!
	if ((!d->isEPI) && (d->CSA.numDti == 1))
		d->CSA.numDti = 0; // issue449
	if (d->CSA.numDti < 1)
		return;
	if ((toupper(d->patientOrient[0]) == 'H') && (toupper(d->patientOrient[1]) == 'F') && (toupper(d->patientOrient[2]) == 'S'))
		; // participant was head first supine
	else {
		printWarning("Limited validation for non-HFS (Head first supine) GE DTI: confirm gradient vector transformation\n");
	}
	bool col = false;
	if (d->phaseEncodingRC == 'C')
		col = true;
	else if (d->phaseEncodingRC != 'R') {
		printWarning("Unable to determine DTI gradients, 0018,1312 should be either R or C");
		return;
	}
	if (abs(sliceDir) != 3)
		printWarning("Limited validation for non-Axial DTI: confirm gradient vector transformation.\n");
	// GE vectors from Xiangrui Li' dicm2nii, validated with datasets from https://www.nitrc.org/plugins/mwiki/index.php/dcm2nii:MainPage#Diffusion_Tensor_Imaging
	//
	// GE → FSL bvec (see issue 970) for unit vector
	// 1) Apply plane-dependent flip first
	// 2) Always negate Y
	// 3) ROW swap/flip (if !col)
	// 4) Negate all components (compatibility)
	ivec3 flp;
	if (abs(sliceDir) == 1)
		flp = setiVec3(1, 1, 0); // SAGITTAL
	else if (abs(sliceDir) == 2)
		flp = setiVec3(0, 1, 1); // CORONAL
	else if (abs(sliceDir) == 3)
		flp = setiVec3(0, 0, 1); // AXIAL
	else {
		printMessage("Impossible GE slice orientation!");
		flp = setiVec3(0, 0, 1); // AXIAL???
	}
	if (sliceDir < 0)
		flp.v[2] = 1 - flp.v[2];
	if ((isVerbose) || (!col)) {
		printMessage("Saving %d DTI gradients. GE Reorienting %s : please validate. isCol=%d sliceDir=%d flp=%d %d %d\n", d->CSA.numDti, d->protocolName, col, sliceDir, flp.v[0], flp.v[1], flp.v[2]);
		if (!col)
			printWarning("Reorienting for ROW phase-encoding untested.\n");
	}
	bool scaledBValWarning = false;
	for (int i = 0; i < d->CSA.numDti; i++) {
		float vLen = sqrt((vx[i].V[1] * vx[i].V[1]) + (vx[i].V[2] * vx[i].V[2]) + (vx[i].V[3] * vx[i].V[3]));
		if ((vx[i].V[0] <= FLT_EPSILON) || (vLen <= FLT_EPSILON)) { // bvalue=0
			for (int v = 1; v < 4; v++)
				vx[i].V[v] = 0.0f;
			continue; // do not normalize or reorient 0 vectors
		}
		if ((vLen > 0.03) && (vLen < 0.97)) {
			// bVal scaled by norm(g)^2 issue163,245
			float bValtemp = 0, bVal = 0, bVecScale = 0;
			// rounding by 5 with minimum of 5 if b-value > 0
			bValtemp = vx[i].V[0] * (vLen * vLen);
			if (bValtemp > 0 && bValtemp < 5) {
				bVal = 5;
			} else {
				bVal = (int)((bValtemp + 2.5f) / 5) * 5;
			}
			if (bVal == 0)
				bVecScale = 0;
			else {
				bVecScale = sqrt((float)vx[i].V[0] / bVal);
			}
			if (!scaledBValWarning) {
				printMessage("GE BVal scaling (e.g. %g -> %g s/mm^2)\n", vx[i].V[0], bVal);
				scaledBValWarning = true;
			}
			vx[i].V[0] = bVal;
			vx[i].V[1] = vx[i].V[1] * bVecScale;
			vx[i].V[2] = vx[i].V[2] * bVecScale;
			vx[i].V[3] = vx[i].V[3] * bVecScale;
		}
		for (int v = 0; v < 3; v++)
			if (flp.v[v] == 1)
				vx[i].V[v + 1] = -vx[i].V[v + 1];
		vx[i].V[2] = -vx[i].V[2]; // we read out Y-direction opposite order as dicm2nii, see also opts.isFlipY
		// 3) ROW swap/flip (if !col) (see issue 970)
		if (!col) { // rows need to be swizzled
					// see Stanford dataset Ax_DWI_Tetrahedral_7 unable to resolve between possible solutions
					//  http://www.nitrc.org/plugins/mwiki/index.php/dcm2nii:MainPage#Diffusion_Tensor_Imaging
			float swap = vx[i].V[1];
			vx[i].V[1] = vx[i].V[2];
			vx[i].V[2] = swap;
			vx[i].V[1] = -vx[i].V[1]; // because of transpose?
		}
	}
	// These next lines are only so files appear identical to old versions of dcm2niix:
	//  dicm2nii and dcm2niix generate polar opposite gradient directions.
	//  this does not matter, since intensity is the normal of the gradient vector.
	for (int i = 0; i < d->CSA.numDti; i++)
		for (int v = 1; v < 4; v++)
			vx[i].V[v] = -vx[i].V[v];
	// These next lines convert any "-0" values to "0"
	for (int i = 0; i < d->CSA.numDti; i++)
		for (int v = 1; v < 4; v++)
			if (isSameFloat(vx[i].V[v], -0))
				vx[i].V[v] = 0.0f;
} // geCorrectBvecs()

void siemensPhilipsCorrectBvecs(struct TDICOMdata *d, int sliceDir, struct TDTI *vx, int isVerbose) {
	// see Matthew Robson's http://users.fmrib.ox.ac.uk/~robson/internal/Dicom2Nifti111.m
	// convert DTI vectors from scanner coordinates to image frame of reference
	// Uses 6 orient values from ImageOrientationPatient (0020,0037)
	//  requires PatientPosition 0018,5100 is HFS (head first supine)
	if ((!d->isBVecWorldCoordinates) && (d->manufacturer != kMANUFACTURER_MEDISO) && (d->manufacturer != kMANUFACTURER_BRUKER) && (d->manufacturer != kMANUFACTURER_TOSHIBA) && (d->manufacturer != kMANUFACTURER_HITACHI) && (d->manufacturer != kMANUFACTURER_UIH) && (d->manufacturer != kMANUFACTURER_SIEMENS) && (d->manufacturer != kMANUFACTURER_PHILIPS))
		return;
	if (d->CSA.numDti < 1)
		return;
	if (d->manufacturer == kMANUFACTURER_UIH) {
		for (int i = 0; i < d->CSA.numDti; i++) {
			vx[i].V[2] = -vx[i].V[2];
			for (int v = 0; v < 4; v++)
				if (vx[i].V[v] == -0.0f)
					vx[i].V[v] = 0.0f; // remove sign from values that are virtually zero
		}
		// simple diagnostics for data prior to realignment: useful as first direction is the same for al Philips sequences
		// for (int i = 0; i < 3; i++)
		//	printf("%g = %g %g %g\n", vx[i].V[0], vx[i].V[1], vx[i].V[2], vx[i].V[3]);
		return;
	} // https://github.com/rordenlab/dcm2niix/issues/225
	if ((toupper(d->patientOrient[0]) == 'H') && (toupper(d->patientOrient[1]) == 'F') && (toupper(d->patientOrient[2]) == 'S'))
		; // participant was head first supine
	else {
		printMessage("Check bvecs: expected Patient Position (0018,5100) to be 'HFS' not '%s'\n", d->patientOrient);
		// return; //see https://github.com/rordenlab/dcm2niix/issues/238
	}
	float minBvalThreshold = 6.0;
	if (d->manufacturer == kMANUFACTURER_SIEMENS)
		minBvalThreshold = 50.0;
	vec3 read_vector = setVec3(d->orient[1], d->orient[2], d->orient[3]);
	vec3 phase_vector = setVec3(d->orient[4], d->orient[5], d->orient[6]);
	vec3 slice_vector = crossProduct(read_vector, phase_vector);
	read_vector = nifti_vect33_norm(read_vector);
	phase_vector = nifti_vect33_norm(phase_vector);
	slice_vector = nifti_vect33_norm(slice_vector);
	for (int i = 0; i < d->CSA.numDti; i++) {
		float vLen = sqrt((vx[i].V[1] * vx[i].V[1]) + (vx[i].V[2] * vx[i].V[2]) + (vx[i].V[3] * vx[i].V[3]));
		if ((vx[i].V[0] <= FLT_EPSILON) || (vLen <= FLT_EPSILON)) { // bvalue=0
			if ((vx[i].V[0] > minBvalThreshold) && (!d->isDerived)) // Philip stores n.b. UIH B=1.25126 Vec=0,0,0 while Philips stored isotropic images
				printWarning("Volume %d appears to be derived image ADC/Isotropic (non-zero b-value with zero vector length)\n", i);
			continue; // do not normalize or reorient b0 vectors
		} // if bvalue=0
		vec3 bvecs_old = setVec3(vx[i].V[1], vx[i].V[2], vx[i].V[3]);
		vec3 bvecs_new = setVec3(dotProduct(bvecs_old, read_vector), dotProduct(bvecs_old, phase_vector), dotProduct(bvecs_old, slice_vector));
		bvecs_new = nifti_vect33_norm(bvecs_new);
		vx[i].V[1] = bvecs_new.v[0];
		vx[i].V[2] = -bvecs_new.v[1];
		vx[i].V[3] = bvecs_new.v[2];
		if (abs(sliceDir) == kSliceOrientMosaicNegativeDeterminant)
			vx[i].V[2] = -vx[i].V[2];
		for (int v = 0; v < 4; v++)
			if (vx[i].V[v] == -0.0f)
				vx[i].V[v] = 0.0f; // remove sign from values that are virtually zero
	} // for each direction
	if (d->isVectorFromBMatrix) {
		printWarning("Saving %d DTI gradients. Eddy users: B-matrix does not encode b-vector polarity (issue 265).\n", d->CSA.numDti);
	} else if (abs(sliceDir) == kSliceOrientMosaicNegativeDeterminant) {
		printWarning("Saving %d DTI gradients. Validate vectors (matrix had a negative determinant).\n", d->CSA.numDti); // perhaps Siemens sagittal
	} else if ((d->sliceOrient == kSliceOrientTra) || (d->manufacturer != kMANUFACTURER_PHILIPS)) {
		if (isVerbose)
			printMessage("Saving %d DTI gradients. Validate vectors.\n", d->CSA.numDti);
	} else if (d->sliceOrient == kSliceOrientUnknown)
		printWarning("Saving %d DTI gradients. Validate vectors (image slice orientation not reported, e.g. 2001,100B).\n", d->CSA.numDti);
	if (d->manufacturer == kMANUFACTURER_BRUKER)
		printWarning("Bruker DTI support experimental (issue 265).\n");
} // siemensPhilipsCorrectBvecs()

bool isNanPosition(struct TDICOMdata d) { // in 2007 some Siemens RGB DICOMs did not include the PatientPosition 0020,0032 tag
	if (isnan(d.patientPosition[1]))
		return true;
	if (isnan(d.patientPosition[2]))
		return true;
	if (isnan(d.patientPosition[3]))
		return true;
	return false;
} // isNanPosition()

bool isSamePosition(struct TDICOMdata d, struct TDICOMdata d2) {
	if (isNanPosition(d) || isNanPosition(d2))
		return false;
	if (!isSameFloat(d.patientPosition[1], d2.patientPosition[1]))
		return false;
	if (!isSameFloat(d.patientPosition[2], d2.patientPosition[2]))
		return false;
	if (!isSameFloat(d.patientPosition[3], d2.patientPosition[3]))
		return false;
	return true;
} // isSamePosition()

void nii_saveText(char pathoutname[], struct TDICOMdata d, struct TDCMopts opts, struct nifti_1_header *h, char *dcmname) {
	if (!opts.isCreateText)
		return;
	char txtname[2048] = {""};
	strcpy(txtname, pathoutname);
	strcat(txtname, ".txt");
	// printMessage("Saving text %s\n",txtname);
	FILE *fp = fopen(txtname, "w");
	fprintf(fp, "%s\tField Strength:\t%g\tProtocolName:\t%s\tScanningSequence00180020:\t%s\tTE:\t%g\tTR:\t%g\tSeriesNum:\t%ld\tAcquNum:\t%d\tImageNum:\t%d\tImageComments:\t%s\tDateTime:\t%f\tName:\t%s\tConvVers:\t%s\tDoB:\t%s\tGender:\t%c\tAge:\t%s\tDimXYZT:\t%d\t%d\t%d\t%d\tCoil:\t%d\tEchoNum:\t%d\tOrient(6)\t%g\t%g\t%g\t%g\t%g\t%g\tbitsAllocated\t%d\tInputName\t%s\n",
			pathoutname, d.fieldStrength, d.protocolName, d.scanningSequence, d.TE, d.TR, d.seriesNum, d.acquNum, d.imageNum, d.imageComments,
			d.dateTime, d.patientName, kDCMvers, d.patientBirthDate, d.patientSex, d.patientAge, h->dim[1], h->dim[2], h->dim[3], h->dim[4],
			d.coilCrc, d.echoNum, d.orient[1], d.orient[2], d.orient[3], d.orient[4], d.orient[5], d.orient[6],
			d.bitsAllocated, dcmname);
	fclose(fp);
} // nii_saveText()

#define myReadAsciiCsa

#ifdef myReadAsciiCsa
// read from the ASCII portion of the Siemens CSA series header
//  this is not recommended: poorly documented
//  it is better to stick to the binary portion of the Siemens CSA image header

#if defined(_WIN64) || defined(_WIN32) || defined(__sun) || (defined(__APPLE__) && defined(__POWERPC__))
// https://opensource.apple.com/source/Libc/Libc-1044.1.2/string/FreeBSD/memmem.c
/*-
 * Copyright (c) 2005 Pascal Gloor <pascal.gloor@spale.com>
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. The name of the author may not be used to endorse or promote
 *    products derived from this software without specific prior written
 *    permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */
const void *memmem(const char *l, size_t l_len, const char *s, size_t s_len) {
	char *cur, *last;
	const char *cl = (const char *)l;
	const char *cs = (const char *)s;
	/* we need something to compare */
	if (l_len == 0 || s_len == 0)
		return NULL;
	/* "s" must be smaller or equal to "l" */
	if (l_len < s_len)
		return NULL;
	/* special case where s_len == 1 */
	if (s_len == 1)
		return memchr(l, (int)*cs, l_len);
	/* the last position where its possible to find "s" in "l" */
	last = (char *)cl + l_len - s_len;
	for (cur = (char *)cl; cur <= last; cur++)
		if (cur[0] == cs[0] && memcmp(cur, cs, s_len) == 0)
			return cur;
	return NULL;
}
// n.b. memchr returns "const void *" not "void *" for Windows C++ https://msdn.microsoft.com/en-us/library/d7zdhf37.aspx
#endif // for systems without memmem

int readKeyN1(const char *key, char *buffer, int remLength) { // look for text key in binary data stream, return subsequent integer value
	char *keyPos = (char *)memmem(buffer, remLength, key, strlen(key));
	if (!keyPos)
		return -1;
	int ret = 0;
	int i = (int)strlen(key);
	// remLength spans the whole buffer, but i indexes from keyPos
	int remKey = remLength - (int)(keyPos - buffer);
	while ((i < remKey) && (keyPos[i] != 0x0A)) {
		if (keyPos[i] >= '0' && keyPos[i] <= '9')
			ret = (10 * ret) + keyPos[i] - '0';
		i++;
	}
	return ret;
} // readKeyN1() //return -1 if key not found

int readKey(const char *key, char *buffer, int remLength) { // look for text key in binary data stream, return subsequent integer value
	int ret = 0;
	char *keyPos = (char *)memmem(buffer, remLength, key, strlen(key));
	if (!keyPos)
		return ret;
	int i = (int)strlen(key);
	int remKey = remLength - (int)(keyPos - buffer);
	while ((i < remKey) && (keyPos[i] != 0x0A)) {
		if (keyPos[i] >= '0' && keyPos[i] <= '9')
			ret = (10 * ret) + keyPos[i] - '0';
		i++;
	}
	return ret;
} // readKey() //return 0 if key not found

float readKeyFloatNan(const char *key, char *buffer, int remLength) { // look for text key in binary data stream, return subsequent integer value
	char *keyPos = (char *)memmem(buffer, remLength, key, strlen(key));
	if (!keyPos)
		return NAN;
	char str[kDICOMStr];
	int nStr = 0;
	int i = (int)strlen(key);
	int remKey = remLength - (int)(keyPos - buffer);
	while ((i < remKey) && (keyPos[i] != 0x0A)) {
		if (((keyPos[i] >= '0' && keyPos[i] <= '9') || (keyPos[i] == '.') || (keyPos[i] == '-')) && (nStr < (kDICOMStr - 1)))
			str[nStr++] = keyPos[i];
		i++;
	}
	str[nStr] = 0;
	if (nStr < 1)
		return NAN;
	return atof(str);
} // readKeyFloatNan()

float readKeyFloat(const char *key, char *buffer, int remLength) { // look for text key in binary data stream, return subsequent integer value
	char *keyPos = (char *)memmem(buffer, remLength, key, strlen(key));
	if (!keyPos)
		return 0.0;
	char str[kDICOMStr];
	int nStr = 0;
	int i = (int)strlen(key);
	int remKey = remLength - (int)(keyPos - buffer);
	while ((i < remKey) && (keyPos[i] != 0x0A)) {
		if (((keyPos[i] >= '0' && keyPos[i] <= '9') || (keyPos[i] == '.') || (keyPos[i] == '-')) && (nStr < (kDICOMStr - 1)))
			str[nStr++] = keyPos[i];
		i++;
	}
	str[nStr] = 0;
	if (nStr < 1)
		return 0.0;
	return atof(str);
} // readKeyFloat()

void readKeyStrLen(const char *key, char *buffer, int remLength, char *outStr, int outStrLen) {
	// if key is CoilElementID.tCoilID the string 'CoilElementID.tCoilID = 	""Head_32""' returns 'Head32'
	strcpy(outStr, "");
	char *keyPos = (char *)memmem(buffer, remLength, key, strlen(key));
	if (!keyPos)
		return;
	int i = (int)strlen(key);
	int outLen = 0;
	bool isQuote = false;
	int remKey = remLength - (int)(keyPos - buffer);
	while ((i < remKey) && (keyPos[i] != 0x0A)) {
		if ((isQuote) && (keyPos[i] != '"') && (outLen < (outStrLen - 1)))
			outStr[outLen++] = keyPos[i];
		if (keyPos[i] == '"') {
			if (outLen > 0)
				break;
			isQuote = true;
		}
		i++;
	}
	outStr[outLen] = 0;
} // readKeyStr()

void readKeyStr(const char *key, char *buffer, int remLength, char *outStr) {
	readKeyStrLen(key, buffer, remLength, outStr, kDICOMStrLarge);
} // readKeyStr()

int phoenixOffsetCSASeriesHeader(unsigned char *buff, int lLength) {
	// returns offset to ASCII Phoenix data
	if (lLength < 36)
		return 0;
	if ((buff[0] != 'S') || (buff[1] != 'V') || (buff[2] != '1') || (buff[3] != '0'))
		return EXIT_FAILURE;
	int lPos = 8; // skip 8 bytes of data, 'SV10' plus 2 32-bit values unused1 and unused2
	int lnTag = buff[lPos] + (buff[lPos + 1] << 8) + (buff[lPos + 2] << 16) + (buff[lPos + 3] << 24);
	if ((buff[lPos + 4] != 77) || (lnTag < 1))
		return 0;
	lPos += 8; // skip 8 bytes of data, 32-bit lnTag plus 77 00 00 0
	TCSAtag tagCSA;
	TCSAitem itemCSA;
	for (int lT = 1; lT <= lnTag; lT++) {
		if (lPos > lLength - (int)sizeof(tagCSA))
			return 0;
		memcpy(&tagCSA, &buff[lPos], sizeof(tagCSA)); // read tag
		tagCSA.name[sizeof(tagCSA.name) - 1] = 0;
		if (!littleEndianPlatform())
			nifti_swap_4bytes(1, &tagCSA.nitems);
		if (tagCSA.nitems > 128) {
			printError("%d n_tags CSA Series Header corrupted (0029,1020 ) see issue 633.\n", tagCSA.nitems);
			return EXIT_FAILURE;
		}
		// printf("%d CSA of %s %d\n",lPos, tagCSA.name, tagCSA.nitems);
		lPos += sizeof(tagCSA);
		if (strcmp(tagCSA.name, "MrPhoenixProtocol") == 0)
			return lPos;
		for (int lI = 1; lI <= tagCSA.nitems; lI++) {
			if (lPos > lLength - (int)sizeof(itemCSA))
				return 0;
			memcpy(&itemCSA, &buff[lPos], sizeof(itemCSA));
			lPos += sizeof(itemCSA);
			if (!littleEndianPlatform())
				nifti_swap_4bytes(1, &itemCSA.xx2_Len);
			if ((itemCSA.xx2_Len < 0) || (itemCSA.xx2_Len > lLength - lPos))
				return 0;
			lPos += ((itemCSA.xx2_Len + 3) / 4) * 4;
		}
	}
	return 0;
} // phoenixOffsetCSASeriesHeader()

#define kMaxWipFree 64

// out[k * stride] = reader("<prefix>k<suffix>") for k < n (n <= 512) in one pass over prefix hits: a full scan per absent index dominated XA conversion.
static void readKeyArray(const char *prefix, const char *suffix, char *buffer, int remLength, float *out, int stride, int n, float (*reader)(const char *, char *, int)) {
	bool seen[512] = {false};
	if (n > 512)
		n = 512;
	size_t plen = strlen(prefix), slen = strlen(suffix);
	char *end = buffer + remLength;
	for (char *p = buffer; (p < end) && (p = (char *)memmem(p, end - p, prefix, plen)); p++) {
		char *d = p + plen;
		int k = 0, nDigits = 0;
		while ((d < end) && (*d >= '0') && (*d <= '9') && (nDigits < 6)) {
			k = k * 10 + (*d++ - '0');
			nDigits++;
		}
		if ((nDigits < 1) || ((size_t)(end - d) < slen) || (memcmp(d, suffix, slen) != 0) || ((nDigits > 1) && (p[plen] == '0')) || (k >= n) || (seen[k]))
			continue;
		seen[k] = true;
		char key[1024];
		snprintf(key, sizeof(key), "%s%d%s", prefix, k, suffix);
		out[k * stride] = reader(key, p, (int)(end - p));
	}
}
#define freeDiffusionMaxN 512
typedef struct {
	float TE0, TE1, delayTimeInTR, phaseOversampling, phaseResolution, txRefAmp, accelFactTotal;
	int lInvContrasts, lContrasts, lConc, turboFactor, phaseEncodingLines, existUcImageNumb, ucMode, baseResolution, interp, partialFourier, echoSpacing,
		difBipolar, parallelReductionFactorInPlane, refLinesPE, combineMode, patMode, ucMTC, accelFact3D, freeDiffusionN;
	float alFree[kMaxWipFree];
	float adFree[kMaxWipFree];
	float alTI[kMaxWipFree];
	float alTE[kMaxWipFree]; // Phoenix Protocol multi-echo TE list (us); sLASER sums these for total EchoTime (spec2nii dicomfunctions.py:649)
	float sPostLabelingDelay, ulLabelingDuration, dAveragesDouble, dThickness, ulShape, sPositionDTra, sNormalDTra;
	vec3 freeDiffusionVec[freeDiffusionMaxN];
} TCsaAscii;

void siemensCsaAscii(const char *filename, TCsaAscii *csaAscii, int csaOffset, int csaLength, float *shimSetting, char *coilID, char *consistencyInfo, char *coilElements, char *pulseSequenceDetails, char *fmriExternalInfo, char *protocolName, char *wipMemBlock, bool *combinedSpoiling = NULL) {
	// reads ASCII portion of CSASeriesHeaderInfo and returns lEchoTrainDuration or lEchoSpacing value
	//  returns 0 if no value found
	csaAscii->sPostLabelingDelay = 0.0;
	csaAscii->ulLabelingDuration = 0.0;
	csaAscii->TE0 = 0.0;
	csaAscii->TE1 = 0.0;
	csaAscii->delayTimeInTR = -0.001;
	csaAscii->phaseOversampling = 0.0;
	csaAscii->phaseResolution = 0.0;
	csaAscii->txRefAmp = 0.0;
	csaAscii->phaseEncodingLines = 0;
	csaAscii->existUcImageNumb = 0;
	csaAscii->ucMode = -1;
	csaAscii->baseResolution = 0;
	csaAscii->interp = 0;
	csaAscii->partialFourier = 0;
	csaAscii->echoSpacing = 0;
	csaAscii->lInvContrasts = 0;
	csaAscii->turboFactor = 0;
	if (combinedSpoiling)
		*combinedSpoiling = false;
	csaAscii->lContrasts = 0;
	csaAscii->lConc = 0; // sSliceArray.lConc (concatenations); DZNE 3D-EPI encodes "multi-echo shots" here (issue 1024)
	csaAscii->difBipolar = 0; // 0=not assigned,1=bipolar,2=monopolar
	csaAscii->parallelReductionFactorInPlane = 0;
	csaAscii->accelFact3D = 0; // lAccelFact3D
	csaAscii->accelFactTotal = 0.0;
	csaAscii->refLinesPE = 0;
	csaAscii->combineMode = 0;
	csaAscii->patMode = 0;
	csaAscii->ucMTC = 0;
	csaAscii->freeDiffusionN = 0;
	for (int i = 0; i < 8; i++)
		shimSetting[i] = 0.0;
	strcpy(coilID, "");
	strcpy(consistencyInfo, "");
	strcpy(coilElements, "");
	strcpy(pulseSequenceDetails, "");
	strcpy(fmriExternalInfo, "");
	strcpy(wipMemBlock, "");
	strcpy(protocolName, "");
	if ((csaOffset < 0) || (csaLength < 8))
		return;
	FILE *pFile = fopen(filename, "rb");
	if (pFile == NULL)
		return;
	fseek(pFile, 0, SEEK_END);
	long lSize = ftell(pFile);
	if (lSize < (csaOffset + csaLength)) {
		fclose(pFile);
		return;
	}
	fseek(pFile, csaOffset, SEEK_SET);
	char *buffer = (char *)malloc(csaLength);
	if (buffer == NULL) {
		fclose(pFile); // M2 fix (audit round-5): leaked pFile on OOM
		return;
	}
	size_t result = fread(buffer, 1, csaLength, pFile);
	if ((int)result != csaLength) {
		free(buffer); // M2 fix (audit round-5): leaked buffer + pFile on short read
		fclose(pFile);
		return;
	}
	fclose(pFile);
	// next bit complicated: restrict to ASCII portion to avoid buffer overflow errors in BINARY portion
	int startAscii = phoenixOffsetCSASeriesHeader((unsigned char *)buffer, csaLength);
	// n.b. previous function parses binary V* "SV10" portion of header
	//  it will return "EXIT_FAILURE for text based X* "<XProtocol>"
	int csaLengthTrim = csaLength;
	char *bufferTrim = buffer;
	if ((startAscii > 0) && (startAscii < csaLengthTrim)) { // ignore binary data at start
		bufferTrim += startAscii;
		csaLengthTrim -= startAscii;
	}
	char keyStr[] = "### ASCCONV BEGIN"; // skip to start of ASCII often "### ASCCONV BEGIN ###" but also "### ASCCONV BEGIN object=MrProtDataImpl@MrProtocolData"
	char *keyPos = (char *)memmem(bufferTrim, csaLengthTrim, keyStr, strlen(keyStr));
	if (keyPos) {
		// We can detect multi-echo MPRAGE here, e.g. "lContrasts = 4"- but ideally we want an earlier detection
		csaLengthTrim -= (keyPos - bufferTrim);
// FmriExternalInfo listed AFTER AscConvEnd and uses different delimiter ||
//  char keyStrExt[] = "FmriExternalInfo";
//  readKeyStr(keyStrExt, keyPos, csaLengthTrim, fmriExternalInfo);
#define myCropAtAscConvEnd
#ifdef myCropAtAscConvEnd
		char keyStrEnd[] = "### ASCCONV END";
		char *keyPosEnd = (char *)memmem(keyPos, csaLengthTrim, keyStrEnd, strlen(keyStrEnd));
		if ((keyPosEnd) && ((keyPosEnd - keyPos) < csaLengthTrim)) // ignore binary data at end
			csaLengthTrim = (int)(keyPosEnd - keyPos);
#endif
		char keyStrLns[] = "sKSpace.lPhaseEncodingLines";
		csaAscii->phaseEncodingLines = readKey(keyStrLns, keyPos, csaLengthTrim);
		char keyStrUcImg[] = "sSliceArray.ucImageNumb"; // some non-mosaics like ToF include "sSliceArray.ucImageNumbSag"
		csaAscii->existUcImageNumb = readKey(keyStrUcImg, keyPos, csaLengthTrim);
		char keyStrUcMode[] = "sSliceArray.ucMode";
		csaAscii->ucMode = readKeyN1(keyStrUcMode, keyPos, csaLengthTrim);
		char keyStrBase[] = "sKSpace.lBaseResolution";
		csaAscii->baseResolution = readKey(keyStrBase, keyPos, csaLengthTrim);
		char keyStrInterp[] = "sKSpace.uc2DInterpolation";
		csaAscii->interp = readKey(keyStrInterp, keyPos, csaLengthTrim);
		char keyStrPF[] = "sKSpace.ucPhasePartialFourier";
		csaAscii->partialFourier = readKey(keyStrPF, keyPos, csaLengthTrim);
		char keyStrES[] = "sFastImaging.lEchoSpacing";
		csaAscii->echoSpacing = readKey(keyStrES, keyPos, csaLengthTrim);
		char keyStrNumInv[] = "lInvContrasts";
		csaAscii->lInvContrasts = readKey(keyStrNumInv, keyPos, csaLengthTrim);
		char keyStrTurbo[] = "sFastImaging.lTurboFactor";
		csaAscii->turboFactor = readKey(keyStrTurbo, keyPos, csaLengthTrim);
		if (combinedSpoiling)
			*combinedSpoiling = (readKey("sFastImaging.ucIncrGradientSpoiling", keyPos, csaLengthTrim) == 1) &&
								(readKey("sFastImaging.ulEnableRFSpoiling", keyPos, csaLengthTrim) == 1);
		char keyStrNumEcho[] = "lContrasts";
		csaAscii->lContrasts = readKey(keyStrNumEcho, keyPos, csaLengthTrim);
		// issue 1024: number of concatenations. On the DZNE 3D-EPI (vx_ep3d) this
		// is the "Multi-echo Shots" factor — each concatenation is a separate pass
		// through the slab, so the true volume TR is the single-pass VolTR x lConc.
		char keyStrConc[] = "sSliceArray.lConc";
		csaAscii->lConc = readKey(keyStrConc, keyPos, csaLengthTrim);
		// TODO: read sAsl.ulSuppressionMode for required BackgroundSuppression
		char keyStrDS[] = "sDiffusion.dsScheme";
		csaAscii->difBipolar = readKey(keyStrDS, keyPos, csaLengthTrim);
		if (csaAscii->difBipolar == 0) {
			char keyStrROM[] = "ucReadOutMode";
			csaAscii->difBipolar = readKey(keyStrROM, keyPos, csaLengthTrim);
			if ((csaAscii->difBipolar >= 1) && (csaAscii->difBipolar <= 2)) { // E11C Siemens/CMRR dsScheme: 1=bipolar, 2=unipolar, B17 CMRR ucReadOutMode 0x1=monopolar, 0x2=bipolar
				csaAscii->difBipolar = 3 - csaAscii->difBipolar;
			} // https://github.com/poldracklab/fmriprep/pull/1359#issuecomment-448379329
		}
		char keyStrAF[] = "sPat.lAccelFactPE";
		csaAscii->parallelReductionFactorInPlane = readKey(keyStrAF, keyPos, csaLengthTrim);
		char keyStrAF3D[] = "sPat.lAccelFact3D";
		csaAscii->accelFact3D = readKey(keyStrAF3D, keyPos, csaLengthTrim);
		char keyStrAFTotal[] = "sPat.dTotalAccelFact";
		csaAscii->accelFactTotal = readKeyFloat(keyStrAFTotal, keyPos, csaLengthTrim);
		// issue 672: the tag "sSliceAcceleration.lMultiBandFactor" is not reliable:
		//   series 7 dcm_qa_xa30 has x3 multiband, but this tag reports "1" (perhaps cmrr sequences)
		// char keyStrMB[] = "sSliceAcceleration.lMultiBandFactor";
		// csaAscii->multiBandFactor = readKey(keyStrMB, keyPos, csaLengthTrim);
		char keyStrRef[] = "sPat.lRefLinesPE";
		csaAscii->refLinesPE = readKey(keyStrRef, keyPos, csaLengthTrim);
		char keyStrCombineMode[] = "ucCoilCombineMode";
		csaAscii->combineMode = readKeyN1(keyStrCombineMode, keyPos, csaLengthTrim);
		// BIDS CoilCombinationMethod <- Siemens 'Coil Combine Mode' CSA ucCoilCombineMode 1 = Sum of Squares, 2 = Adaptive Combine,
		// printf("CoilCombineMode %d\n", csaAscii->combineMode);
		char keyStrPATMode[] = "sPat.ucPATMode"; // n.b. field set even if PAT not enabled, e.g. will list SENSE for a R-factor of 1
		csaAscii->patMode = readKeyN1(keyStrPATMode, keyPos, csaLengthTrim);
		char keyStrucMTC[] = "sPrepPulses.ucMTC"; // n.b. field set even if PAT not enabled, e.g. will list SENSE for a R-factor of 1
		csaAscii->ucMTC = readKeyN1(keyStrucMTC, keyPos, csaLengthTrim);
		// printf("PATMODE %d\n", csaAscii->patMode);
		// char keyStrETD[] = "sFastImaging.lEchoTrainDuration";
		//*echoTrainDuration = readKey(keyStrETD, keyPos, csaLengthTrim);
		// char keyStrEF[] = "sFastImaging.lEPIFactor";
		// ret = readKey(keyStrEF, keyPos, csaLengthTrim);
		char keyStrCoil[] = "sCoilElementID.tCoilID";
		readKeyStr(keyStrCoil, keyPos, csaLengthTrim, coilID);
		char keyStrCI[] = "sProtConsistencyInfo.tMeasuredBaselineString";
		// issue848 VE11 reports N4_VE11C_LATEST_20160120
		readKeyStr(keyStrCI, keyPos, csaLengthTrim, consistencyInfo);
		// issue848 VB17 reports N4_VB17A_LATEST_20090307
		if (strlen(consistencyInfo) < 1) {
			char keyStrCI2[] = "sProtConsistencyInfo.tBaselineString";
			readKeyStr(keyStrCI2, keyPos, csaLengthTrim, consistencyInfo);
		}
		// issue848 XA30 reports 63010001
		if (strlen(consistencyInfo) < 1) {
			char keyStrCI3[] = "sProtConsistencyInfo.ulConvFromVersion";
			int vers = readKey(keyStrCI3, keyPos, csaLengthTrim);
			if (vers > 0)
				snprintf(consistencyInfo, 16, "%d", vers);
		}
		char keyStrCS[] = "sCoilSelectMeas.sCoilStringForConversion";
		readKeyStr(keyStrCS, keyPos, csaLengthTrim, coilElements);
		char keyStrSeq[] = "tSequenceFileName";
		readKeyStr(keyStrSeq, keyPos, csaLengthTrim, pulseSequenceDetails);
		char keyStrWipMemBlock[] = "sWipMemBlock.tFree";
		readKeyStrLen(keyStrWipMemBlock, keyPos, csaLengthTrim, wipMemBlock, kDICOMStrExtraLarge);
		char keyStrPn[] = "tProtocolName";
		readKeyStr(keyStrPn, keyPos, csaLengthTrim, protocolName);
		char keyStrTE0[] = "alTE[0]";
		csaAscii->TE0 = readKeyFloatNan(keyStrTE0, keyPos, csaLengthTrim);
		char keyStrTE1[] = "alTE[1]";
		csaAscii->TE1 = readKeyFloatNan(keyStrTE1, keyPos, csaLengthTrim);
		char keyStrPLD[] = "sAsl.sPostLabelingDelay[0]";
		csaAscii->sPostLabelingDelay = readKeyFloatNan(keyStrPLD, keyPos, csaLengthTrim);
		char keyStrLD[] = "sAsl.ulLabelingDuration";
		csaAscii->ulLabelingDuration = readKeyFloatNan(keyStrLD, keyPos, csaLengthTrim);
		// read ALL alTI[*] values
		for (int k = 0; k < kMaxWipFree; k++)
			csaAscii->alTI[k] = NAN;
		char keyStrTiFree[] = "alTI[";
		// check if ANY csaAscii.alFree tags exist
		char *keyPosTi = (char *)memmem(keyPos, csaLengthTrim, keyStrTiFree, strlen(keyStrTiFree));
		if (keyPosTi)
			readKeyArray(keyStrTiFree, "]", keyPos, csaLengthTrim, csaAscii->alTI, 1, kMaxWipFree, readKeyFloatNan);
		// read ALL alTE[*] values. The single-echo DICOM tag (0018,0081)
		// reports just alTE[0]; multi-echo MRS sequences (e.g. Siemens
		// sLASER) split the total echo across alTE[0..N] and downstream
		// tools want the SUM. Mirrors spec2nii dicomfunctions.py:649.
		// TE0/TE1 above stay populated for back-compat (issue400 phase path).
		for (int k = 0; k < kMaxWipFree; k++)
			csaAscii->alTE[k] = NAN;
		char keyStrTeFree[] = "alTE[";
		char *keyPosTe = (char *)memmem(keyPos, csaLengthTrim, keyStrTeFree, strlen(keyStrTeFree));
		if (keyPosTe)
			readKeyArray(keyStrTeFree, "]", keyPos, csaLengthTrim, csaAscii->alTE, 1, kMaxWipFree, readKeyFloatNan);
		// read ALL csaAscii.alFree[*] values
		for (int k = 0; k < kMaxWipFree; k++)
			csaAscii->alFree[k] = 0.0;
		char keyStrAlFree[] = "sWipMemBlock.alFree[";
		// check if ANY csaAscii.alFree tags exist
		char *keyPosFree = (char *)memmem(keyPos, csaLengthTrim, keyStrAlFree, strlen(keyStrAlFree));
		if (keyPosFree)
			readKeyArray(keyStrAlFree, "]", keyPos, csaLengthTrim, csaAscii->alFree, 1, kMaxWipFree, readKeyFloat);
		// read ALL csaAscii.adFree[*] values
		for (int k = 0; k < kMaxWipFree; k++)
			csaAscii->adFree[k] = NAN;
		char keyStrAdFree[50];
		strcpy(keyStrAdFree, "sWipMemBlock.adFree[");
		// char keyStrAdFree[] = "sWipMemBlock.adFree[";
		// check if ANY csaAscii.adFree tags exist
		keyPosFree = (char *)memmem(keyPos, csaLengthTrim, keyStrAdFree, strlen(keyStrAdFree));
		if (!keyPosFree) { //"Wip" -> "WiP", modern -> old Siemens
			strcpy(keyStrAdFree, "sWiPMemBlock.adFree[");
			keyPosFree = (char *)memmem(keyPos, csaLengthTrim, keyStrAdFree, strlen(keyStrAdFree));
		}
		if (keyPosFree)
			readKeyArray(keyStrAdFree, "]", keyPos, csaLengthTrim, csaAscii->adFree, 1, kMaxWipFree, readKeyFloatNan);
		// read labelling plane
		char keyStrDThickness[] = "sRSatArray.asElm[1].dThickness";
		csaAscii->dThickness = readKeyFloat(keyStrDThickness, keyPos, csaLengthTrim);
		if (csaAscii->dThickness > 0.0) {
			char keyStrUlShape[] = "sRSatArray.asElm[1].ulShape";
			csaAscii->ulShape = readKeyFloat(keyStrUlShape, keyPos, csaLengthTrim);
			char keyStrSPositionDTra[] = "sRSatArray.asElm[1].sPosition.dTra";
			csaAscii->sPositionDTra = readKeyFloat(keyStrSPositionDTra, keyPos, csaLengthTrim);
			char keyStrSNormalDTra[] = "sRSatArray.asElm[1].sNormal.dTra";
			csaAscii->sNormalDTra = readKeyFloat(keyStrSNormalDTra, keyPos, csaLengthTrim);
		}
		// Read NEX number of averages
		char keyStrDAveragesDouble[] = "dAveragesDouble";
		csaAscii->dAveragesDouble = readKeyFloat(keyStrDAveragesDouble, keyPos, csaLengthTrim);
		// read delay time
		char keyStrDelay[] = "lDelayTimeInTR";
		csaAscii->delayTimeInTR = readKeyFloat(keyStrDelay, keyPos, csaLengthTrim);
		char keyStrOver[] = "sKSpace.dPhaseOversamplingForDialog";
		csaAscii->phaseOversampling = readKeyFloat(keyStrOver, keyPos, csaLengthTrim);
		char keyStrPhase[] = "sKSpace.dPhaseResolution";
		csaAscii->phaseResolution = readKeyFloat(keyStrPhase, keyPos, csaLengthTrim);
		char keyStrAmp[] = "sTXSPEC.asNucleusInfo[0].flReferenceAmplitude";
		csaAscii->txRefAmp = readKeyFloat(keyStrAmp, keyPos, csaLengthTrim);
		// lower order shims: newer sequences
		char keyStrSh0[] = "sGRADSPEC.asGPAData[0].lOffsetX";
		shimSetting[0] = readKeyFloat(keyStrSh0, keyPos, csaLengthTrim);
		char keyStrSh1[] = "sGRADSPEC.asGPAData[0].lOffsetY";
		shimSetting[1] = readKeyFloat(keyStrSh1, keyPos, csaLengthTrim);
		char keyStrSh2[] = "sGRADSPEC.asGPAData[0].lOffsetZ";
		shimSetting[2] = readKeyFloat(keyStrSh2, keyPos, csaLengthTrim);
		// lower order shims: older sequences
		char keyStrSh0s[] = "sGRADSPEC.lOffsetX";
		if (shimSetting[0] == 0.0)
			shimSetting[0] = readKeyFloat(keyStrSh0s, keyPos, csaLengthTrim);
		char keyStrSh1s[] = "sGRADSPEC.lOffsetY";
		if (shimSetting[1] == 0.0)
			shimSetting[1] = readKeyFloat(keyStrSh1s, keyPos, csaLengthTrim);
		char keyStrSh2s[] = "sGRADSPEC.lOffsetZ";
		if (shimSetting[2] == 0.0)
			shimSetting[2] = readKeyFloat(keyStrSh2s, keyPos, csaLengthTrim);
		// higher order shims: older sequences
		char keyStrSh3[] = "sGRADSPEC.alShimCurrent[0]";
		shimSetting[3] = readKeyFloat(keyStrSh3, keyPos, csaLengthTrim);
		char keyStrSh4[] = "sGRADSPEC.alShimCurrent[1]";
		shimSetting[4] = readKeyFloat(keyStrSh4, keyPos, csaLengthTrim);
		char keyStrSh5[] = "sGRADSPEC.alShimCurrent[2]";
		shimSetting[5] = readKeyFloat(keyStrSh5, keyPos, csaLengthTrim);
		char keyStrSh6[] = "sGRADSPEC.alShimCurrent[3]";
		shimSetting[6] = readKeyFloat(keyStrSh6, keyPos, csaLengthTrim);
		char keyStrSh7[] = "sGRADSPEC.alShimCurrent[4]";
		shimSetting[7] = readKeyFloat(keyStrSh7, keyPos, csaLengthTrim);
		// pull out the directions in the DVI
		char keyStrDVIn[] = "sDiffusion.sFreeDiffusionData.lDiffDirections";
		int nDiffDir = readKey(keyStrDVIn, keyPos, csaLengthTrim);
		csaAscii->freeDiffusionN = min(nDiffDir, freeDiffusionMaxN);

		// printMessage("Free diffusion: %i\n", csaAscii->freeDiffusionN);

		// readKeyFloat gives 0 for an absent component
		for (int k = 0; k < csaAscii->freeDiffusionN; k++)
			csaAscii->freeDiffusionVec[k].v[0] = csaAscii->freeDiffusionVec[k].v[1] = csaAscii->freeDiffusionVec[k].v[2] = 0.0f;
		const char *suffixes[3] = {"].dSag", "].dCor", "].dTra"};
		for (int c = 0; c < 3; c++)
			readKeyArray("sDiffusion.sFreeDiffusionData.asDiffDirVector[", suffixes[c], keyPos, csaLengthTrim, (float *)csaAscii->freeDiffusionVec + c, sizeof(vec3) / sizeof(float), csaAscii->freeDiffusionN, readKeyFloat);
	}
	free(buffer);
	return;
} // siemensCsaAscii()

#endif // myReadAsciiCsa()

#ifndef myDisableZLib
// Uncomment next line to decode GE Protocol Data Block, for caveats see https://github.com/rordenlab/dcm2niix/issues/163
#define myReadGeProtocolBlock
#endif
#ifdef myReadGeProtocolBlock
int geProtocolBlock(const char *filename, int geOffset, int geLength, int isVerbose, int *sliceOrder, int *viewOrder, int *mbAccel, int *nSlices, float *groupDelay, char ioptGE[], char seqStr[]) {
	*sliceOrder = -1;
	*viewOrder = 0;
	*mbAccel = 0;
	*nSlices = 0;
	*groupDelay = 0.0;
	int ret = EXIT_FAILURE;
	if ((geOffset < 0) || (geLength < 20))
		return ret;
	FILE *pFile = fopen(filename, "rb");
	if (pFile == NULL)
		return ret;
	fseek(pFile, 0, SEEK_END);
	long lSize = ftell(pFile);
	if (lSize < (geOffset + geLength)) {
		fclose(pFile);
		return ret;
	}
	fseek(pFile, geOffset, SEEK_SET);
	uint8_t *pCmp = (uint8_t *)malloc(geLength); // uint8_t -> mz_uint8
	if (pCmp == NULL)
		return ret;
	size_t result = fread(pCmp, 1, geLength, pFile);
	if ((int)result != geLength)
		return ret;
	int cmpSz = geLength;
	// http://www.forensicswiki.org/wiki/Gzip
	//  always little endia! http://www.onicos.com/staff/iz/formats/gzip.html
	if (cmpSz < 20)
		return ret;
	if ((pCmp[0] != 31) || (pCmp[1] != 139) || (pCmp[2] != 8))
		return ret; // check signature and deflate algorithm
	uint8_t flags = pCmp[3];
	bool isFNAME = ((flags & 0x08) == 0x08);
	bool isFCOMMENT = ((flags & 0x10) == 0x10);
	int hdrSz = 10;
	if (isFNAME) { // skip null-terminated string FNAME
		for (; hdrSz < cmpSz; hdrSz++)
			if (pCmp[hdrSz] == 0)
				break;
		hdrSz++;
	}
	if (isFCOMMENT) { // skip null-terminated string COMMENT
		for (; hdrSz < cmpSz; hdrSz++)
			if (pCmp[hdrSz] == 0)
				break;
		hdrSz++;
	}
	uint32_t unCmpSz = ((uint32_t)pCmp[cmpSz - 4]) + ((uint32_t)pCmp[cmpSz - 3] << 8) + ((uint32_t)pCmp[cmpSz - 2] << 16) + ((uint32_t)pCmp[cmpSz - 1] << 24);
	// printf(">> %d %d %zu %zu %zu\n", isFNAME, isFCOMMENT, cmpSz, unCmpSz, hdrSz);
	z_stream s;
	memset(&s, 0, sizeof(z_stream));
#ifdef myDisableMiniZ
#define MZ_DEFAULT_WINDOW_BITS 15 // Window bits
#endif
	inflateInit2(&s, -MZ_DEFAULT_WINDOW_BITS);
	uint8_t *pUnCmp = (uint8_t *)malloc((size_t)unCmpSz);
	s.avail_out = unCmpSz;
	s.next_in = pCmp + hdrSz;
	s.avail_in = cmpSz - hdrSz - 8;
	s.next_out = (uint8_t *)pUnCmp;
#ifdef myDisableMiniZ
	ret = inflate(&s, Z_SYNC_FLUSH);
	if (ret != Z_STREAM_END) {
		free(pCmp);
		free(pUnCmp);
		inflateEnd(&s);
		return EXIT_FAILURE;
	}
#else
	ret = mz_inflate(&s, MZ_SYNC_FLUSH);
	if (ret != MZ_STREAM_END) {
		free(pCmp);
		free(pUnCmp);
		inflateEnd(&s);
		return EXIT_FAILURE;
	}
#endif
	// https://groups.google.com/forum/#!msg/comp.protocols.dicom/mxnCkv8A-i4/W_uc6SxLwHQJ
	//  DISCOVERY MR750 / 24\MX\MR Software release:DV24.0_R01_1344.a) are now storing an XML file
	//  <?xml version="1.0" encoding="UTF-8"?>
	if ((pUnCmp[0] == '<') && (pUnCmp[1] == '?'))
		printWarning("New XML-based GE Protocol Block is not yet supported: please report issue on dcm2niix Github page\n");
	char keyStrSO[] = "\nSLICEORDER";
	*sliceOrder = readKeyN1(keyStrSO, (char *)pUnCmp, unCmpSz);
	char keyStrVO[] = "VIEWORDER";
	*viewOrder = readKey(keyStrVO, (char *)pUnCmp, unCmpSz);
	char keyStrMB[] = "MBACCEL";
	*mbAccel = readKey(keyStrMB, (char *)pUnCmp, unCmpSz);
	char keyStrNS[] = "NOSLC";
	*nSlices = readKey(keyStrNS, (char *)pUnCmp, unCmpSz);
	char keyStrDELACQ[] = "DELACQ";
	char DELACQ[kDICOMStrLarge]; // readKeyStr writes with a kDICOMStrLarge bound
	readKeyStr(keyStrDELACQ, (char *)pUnCmp, unCmpSz, DELACQ);
	char keyStrGD[] = "DELACQNOAV";
	*groupDelay = readKeyFloat(keyStrGD, (char *)pUnCmp, unCmpSz);

	char keyStrPSEQ[] = "PSEQ";
	readKeyStr(keyStrPSEQ, (char *)pUnCmp, unCmpSz, seqStr);
	char keyStrIOPT[] = "IOPT";
	readKeyStr(keyStrIOPT, (char *)pUnCmp, unCmpSz, ioptGE);
	char PHASEDELAYS1[10000];
	char keyStrPHASEDELAYS1[] = "PHASEDELAYS1";
	readKeyStr(keyStrPHASEDELAYS1, (char *)pUnCmp, unCmpSz, PHASEDELAYS1);
	if (strstr(ioptGE, "MPh") != NULL) {
		if (strcmp(DELACQ, "Minimum") == 0) {
			*groupDelay = 0;
		}
		if (strstr(ioptGE, "MPhVar") != NULL) {
			*groupDelay = -1;
			// Multiphase EPI with Variable Delays
			// TO-DO
			// NEED TO rescue ALL_PHASES case (=Group delay)
			// IF values in PHASEDELAYS1 are all same except 1st value (0), this case should be same as Group Delay
		}
	}
	if (isVerbose > 1) {
		printMessage("GE Protocol Block %s bytes %d compressed, %d uncompressed @ %d\n", filename, geLength, unCmpSz, geOffset);
		printMessage(" ViewOrder %d SliceOrder %d\n", *viewOrder, *sliceOrder);
		printMessage("%s\n", pUnCmp);
	}
	free(pCmp);
	free(pUnCmp);
	inflateEnd(&s);
	return EXIT_SUCCESS;
}
#endif // myReadGeProtocolBlock()

double dicomTimeToSec(double dicomTime); // forward declaration: defined below, used by JSON writer

void json_StrList(FILE *fp, const char *sLabel, char *sVal) {
	if (strlen(sVal) < 1)
		return;
	fprintf(fp, "\t\"%s\": [\"", sLabel);
	for (size_t i = 0; i < strlen(sVal); i++) {
		if (sVal[i] != '\\') {
			if (i > 0 && sVal[i - 1] == '\\') {
				fprintf(fp, "\", \"");
			}
			unsigned char ch = (unsigned char)sVal[i];
			// Convert ISO-8859-1 to UTF-8
			if (ch < 0x80) {
				// ASCII range: 1-byte UTF-8
				fprintf(fp, "%c", ch);
			} else {
				// Non-ASCII range: 2-byte UTF-8
				fprintf(fp, "%c%c", 0xC0 | (ch >> 6), 0x80 | (ch & 0x3F));
			}
		}
	}
	fprintf(fp, "\"],\n");
}

void json_Str(FILE *fp, const char *sLabel, char *sVal) { // issue131,425
	int len = (int)strlen(sVal);
	if (len < 1)
		return;
	// every input byte escapes to at most two output bytes
	unsigned char *sValEsc = (unsigned char *)malloc(((size_t)len * 2) + 1);
	if (sValEsc == NULL)
		return;
	unsigned char *iVal = (unsigned char *)sVal;
	int o = 0;
	for (int i = 0; i < len; i++) {
		// escape double quote (") and Backslash
		// if ((sVal[i] == '"') || (sVal[i] == '\\') || (sVal[i] == '/')) { //issue640: escape double quotes, back slash, or slash
		if ((sVal[i] == '"') || (sVal[i] == '\\')) { // escape double quotes and back slash
			sValEsc[o] = '\\';
			o++;
		}
		if ((sVal[i] >= 0x01) && (sVal[i] <= 0x07))
			continue; // control characters like "bell"
		// http://dicom.nema.org/medical/dicom/current/output/html/part05.html
		// 0x08 Backspace is replaced with \b
		// 0x09 Tab is replaced with \t
		// 0x0A Newline is replaced with \n
		// 0x0B Escape ??
		// 0x0C Form feed is replaced with \f
		// 0x0D Carriage return is replaced with \r
		if ((sVal[i] >= 0x08) && (sVal[i] <= 0x0D)) {
			sValEsc[o] = '\\';
			o++;
			if (sVal[i] == 0x08)
				sValEsc[o] = 'b';
			if (sVal[i] == 0x09)
				sValEsc[o] = 't';
			if (sVal[i] == 0x0A)
				sValEsc[o] = 'n';
			if (sVal[i] == 0x0B)
				sValEsc[o] = '\\';
			if (sVal[i] == 0x0C)
				sValEsc[o] = 'f';
			if (sVal[i] == 0x0D)
				sValEsc[o] = 'r';
			o++;
			continue;
		}
		// https://stackoverflow.com/questions/4059775/convert-iso-8859-1-strings-to-utf-8-in-c-c
		if (iVal[i] >= 128) {
			sValEsc[o] = 0xc2 + (iVal[i] > 0xbf);
			o++;
			sValEsc[o] = (iVal[i] & 0x3f) + 0x80;
		} else {
			sValEsc[o] = sVal[i];
		}
		o++;
	}
	sValEsc[o] = '\0';
	fprintf(fp, sLabel, sValEsc);
	free(sValEsc);
} // json_Str

void json_FloatNotNan(FILE *fp, const char *sLabel, float sVal) {
	if (isnan(sVal))
		return;
	fprintf(fp, sLabel, sVal);
} // json_Float

void print_FloatNotNan(const char *sLabel, int iVal, float sVal) {
	if (isnan(sVal))
		return;
	printMessage(sLabel, iVal, sVal);
} // json_Float

void json_Float(FILE *fp, const char *sLabel, double sVal) {
	if (!isfinite(sVal)) { // isfinite() defined in C99
		// https://github.com/bids-standard/bids-2-devel/issues/12
		printWarning(sLabel, sVal);
		return;
	}
	if (sVal <= 0.0)
		return;
	fprintf(fp, sLabel, sVal);
} // json_Float

// MRS spectral width source-of-truth shared by the sidecar (json_Float
// SpectralWidth / DwellTime emission ~line 3180) and the NIfTI writer
// (hdr.pixdim[4] in saveDcm2NiiMRS ~line 11618). Prefers the integer-ns
// Siemens private (0021,1142) RealDwellTime when available — float32 CSA
// d.spectralWidth loses ~6 sig figs at typical SVS widths (audit 2026-06-07
// H2). Returns 0.0 when neither source is populated; callers must gate.
static double mrsSpectralWidthHz(const struct TDICOMdata *d) {
	if (d->dwellTime > 0)
		return 1.0e9 / (double)d->dwellTime;
	return d->spectralWidth;
}

void json_Bool(FILE *fp, const char *sLabel, int sVal) {
	// json_Str(fp, "\t\"MTState\"", d.mtState);
	// n.b. in JSON, true and false are lower case, whereas in Python they are capitalized
	// only print 0 and >=1 for false and true, ignore negative values
	if (sVal == 0)
		fprintf(fp, sLabel, "false");
	if (sVal > 0)
		fprintf(fp, sLabel, "true");
} // json_Bool

void rescueProtocolName(struct TDICOMdata *d, const char *filename) {
	// tools like gdcmanon strip protocol name (0018,1030) but for Siemens we can recover it from CSASeriesHeaderInfo (0029,1020)
	if ((d->manufacturer != kMANUFACTURER_SIEMENS) || (d->CSA.SeriesHeader_offset < 1) || (d->CSA.SeriesHeader_length < 1))
		return;
	if (strlen(d->protocolName) > 0)
		return;
#ifdef myReadAsciiCsa
	float shimSetting[8];
	char protocolName[kDICOMStrLarge], fmriExternalInfo[kDICOMStrLarge], coilID[kDICOMStrLarge], consistencyInfo[kDICOMStrLarge], coilElements[kDICOMStrLarge], pulseSequenceDetails[kDICOMStrLarge], wipMemBlock[kDICOMStrExtraLarge];
	TCsaAscii csaAscii;
	siemensCsaAscii(filename, &csaAscii, d->CSA.SeriesHeader_offset, d->CSA.SeriesHeader_length, shimSetting, coilID, consistencyInfo, coilElements, pulseSequenceDetails, fmriExternalInfo, protocolName, wipMemBlock);
	if (strlen(protocolName) >= kDICOMStr)
		protocolName[kDICOMStr - 1] = 0;
	strcpy(d->protocolName, protocolName);
#endif
}

// MR-weighting classifier shared by vendor-specific BIDS modality heuristics.
// Returns one of kMRWeighting{Unknown,T1,T2,PD,T2starw,FLAIR,STIR}.
//
// Source-of-truth order:
//   1. DICOM (0008,9209) AcquisitionContrast if populated to a weighting value
//      (T1/T2/PROTON_DENSITY/T2_STAR/FLUID_ATTENUATED/STIR). Standard tag is
//      vendor-agnostic and authoritative; trust it over the physics estimate.
//      AC values like DIFFUSION / PERFUSION / TOF / FLOW_ENCODED / TAGGING are
//      acquisition-class markers (routed at the dataType level by the BIDS
//      classifiers) — they fall through to physics here so the historical
//      T1/T2/PD/T2starw return space is preserved for legacy callers.
//   2. Bottomley + Ernst-angle physics. T1 = 0.8 * B0^0.38 (sec, gray/white
//      matter), T2* = 0.050 / B0 (sec) — field-scaled so ultra-low field
//      (Hyperfine ~0.064 T) and ultra-high field (7 T+) behave correctly. True
//      T2 changes minimally with B0 vs T2*, so the SE T2 arm uses a fixed
//      45 ms TE threshold rather than a B0-scaled one.
//
// SE arm only needs TE; GRE/Ernst arm additionally requires TR, fieldStrength,
// and flipAngle. Returns kMRWeightingUnknown when no AC value applies AND any
// required input is non-positive (caller falls through to other heuristics),
// or when isVariableFlipAngle is set on the physics fallback — SPACE / tse_vfl
// / FLAIR carry a nominal DICOM flipAngle that does NOT predict contrast (the
// refocusing train is shaped). GRE thresholds (T1: flipAngle >= 1.3*Ernst,
// PD: flipAngle <= 0.7*Ernst, T2*: TE >= 0.5*T2*_est) match the historical
// fl3d_vibe classifier verbatim.
int MRWeightingGuess(struct TDICOMdata *d, bool isSpinEcho, bool isVariableFlipAngle) {
	if (d == NULL)
		return kMRWeightingUnknown;
	// (1) DICOM AcquisitionContrast short-circuit for weighting-class values.
	switch (d->acquisitionContrast) {
	case kMRWeightingT1:
	case kMRWeightingT2:
	case kMRWeightingPD:
	case kMRWeightingT2starw:
	case kMRWeightingFLAIR:
	case kMRWeightingSTIR:
		return d->acquisitionContrast;
	default:
		break;
	}
	// (2) Physics fallback.
	if (d->TE <= 0.0f)
		return kMRWeightingUnknown;
	if (isVariableFlipAngle)
		return kMRWeightingUnknown;
	double te_sec = (double)d->TE / 1000.0;
	if (isSpinEcho) {
		if (te_sec >= 0.045)
			return kMRWeightingT2;
		if ((d->TR > 0.0f) && ((double)d->TR / 1000.0 <= 1.0)) // short TE + short TR = T1w
			return kMRWeightingT1;
		return kMRWeightingPD;
	}
	if ((d->TR <= 0.0f) || (d->fieldStrength <= 0.0f) || (d->flipAngle <= 0.0f))
		return kMRWeightingUnknown;
	double tr_sec = (double)d->TR / 1000.0;
	double t2star_est = 0.050 / (double)d->fieldStrength;
	if (te_sec >= 0.5 * t2star_est)
		return kMRWeightingT2starw;
	double t1_est = 0.8 * pow((double)d->fieldStrength, 0.38);
	double ernst_rad = acos(exp(-tr_sec / t1_est));
	double ernst_deg = ernst_rad * (180.0 / M_PI);
	if ((double)d->flipAngle >= 1.3 * ernst_deg)
		return kMRWeightingT1;
	if ((double)d->flipAngle <= 0.7 * ernst_deg)
		return kMRWeightingPD;
	return kMRWeightingPD; // mixed structural default
}

// ---- BIDS heuristic helpers (port of BIDS-Manager sequence_dict.py) -------
// Vendor-agnostic post-pass refinements run after setBidsSiemens/Philips/GE
// to add DWI-derivative routing, task-name hints, and acq-/dir- entity
// extraction. See setBidsHeuristics() below for the policy and CLAUDE.md
// "BIDS-Manager-derived heuristics" section for the design rationale.

static void bidsStrLower(char *dst, const char *src, size_t cap) {
	if (cap == 0)
		return;
	size_t i = 0;
	for (; i + 1 < cap && src != NULL && src[i] != '\0'; i++)
		dst[i] = (char)tolower((unsigned char)src[i]);
	dst[i] = '\0';
}

// Word-boundary character for BIDS-Manager regex (?:^|[_-]) and (?=$|[_-]).
// Mirrors the Python `_DIR_TOKEN` regex spirit: non-alphanumeric = boundary.
static bool bidsIsBoundary(char c) {
	return c == '\0' || c == '_' || c == '-' || c == ' ' ||
		   c == '/' || c == '\\' || c == '.' || c == ',';
}

// Return pointer to first word-boundary occurrence of token in haystack,
// or NULL. Both args must be lowercase. Mirrors `(?:^|[_-])token(?=$|[_-])`.
static const char *bidsFindTokenBdy(const char *haystack, const char *token) {
	if (haystack == NULL || token == NULL || token[0] == '\0')
		return NULL;
	size_t tlen = strlen(token);
	const char *p = haystack;
	while ((p = strstr(p, token)) != NULL) {
		bool startOK = (p == haystack) || bidsIsBoundary(*(p - 1));
		bool endOK = bidsIsBoundary(p[tlen]);
		if (startOK && endOK)
			return p;
		p += 1;
	}
	return NULL;
}

// Splice `_<entity>-<value>` into suffix at canonical BIDS-2 entity order:
//   _task- _acq- _ce- _rec- _dir- _run- _echo- _flip- _inv- _part- _<suffix>
// No-op when the entity is already present. value must be already sanitised
// (alphanumeric only). suffix is the in-place buffer holding the entity
// suffix (e.g. "_dir-AP_run-3_bold"); cap is its byte capacity.
static void bidsInsertEntity(char *suffix, const char *entity, const char *value, size_t cap) {
	if (suffix == NULL || entity == NULL || value == NULL || value[0] == '\0')
		return;
	char marker[16];
	snprintf(marker, sizeof(marker), "_%s-", entity);
	if (strstr(suffix, marker) != NULL)
		return; // already present
	static const char *order[] = {
		"_task-", "_acq-", "_ce-", "_rec-", "_dir-", "_run-",
		"_echo-", "_flip-", "_inv-", "_part-", NULL};
	int myIdx = -1;
	for (int i = 0; order[i] != NULL; i++) {
		if (strcmp(order[i], marker) == 0) {
			myIdx = i;
			break;
		}
	}
	if (myIdx < 0)
		return;
	char *insertAt = NULL;
	for (int i = myIdx + 1; order[i] != NULL; i++) {
		char *found = strstr(suffix, order[i]);
		if (found != NULL && (insertAt == NULL || found < insertAt))
			insertAt = found;
	}
	if (insertAt == NULL) {
		// No later entity. Insert before the trailing _<suffix> word.
		insertAt = strrchr(suffix, '_');
	}
	char tail[kDICOMStrLarge];
	if (insertAt == NULL) {
		// No underscore at all (very short suffix); prepend.
		snprintf(tail, sizeof(tail), "%s", suffix);
		snprintf(suffix, cap, "_%s-%s%s", entity, value, tail);
		return;
	}
	snprintf(tail, sizeof(tail), "%s", insertAt);
	*insertAt = '\0';
	char tmp[kDICOMStrLarge];
	snprintf(tmp, sizeof(tmp), "%s_%s-%s%s", suffix, entity, value, tail);
	snprintf(suffix, cap, "%s", tmp);
}

// Fallback BIDS routing from DICOM (0008,9209) Acquisition Contrast.
// Runs after setBidsSiemens/Philips/GE and setBidsHeuristics. Only fires when
// the vendor cascade and the post-pass both failed to assign a dataType — i.e.
// the file is otherwise unclassified. AC values map to canonical BIDS dataType
// + suffix. Modality is appended to the existing suffix so any `_acq-foo_run-N`
// entity tags the vendor assembly already accumulated are preserved.
//
// Deliberately does NOT override an existing classification: an fMRI series
// with AC=T2 stays func/_bold (vendor cascade caught it via FEEPI); an
// MP2RAGE with AC=T1 stays anat/_UNIT1 (vendor caught it via mp2rage seqDetails);
// a scanner DWI FA map with AC=DIFFUSION stays derivatives/scanner (setBidsHeuristics
// caught it via the fa/adc/colfa text tokens). The fallback only catches files
// the cascade couldn't classify at all.
//
// PERFUSION is intentionally NOT routed here — the DICOM enumeration is
// AcquisitionContrast=PERFUSION, which covers both ASL and DSC/DCE (gad-bolus)
// acquisitions. Routing all of them to perf/_asl would mis-label DSC/DCE files
// with the ASL suffix and produce sidecars missing the required ASL metadata
// (postLabelDelay, ArterialSpinLabelingType, m0scan pairing). The per-vendor
// AC=Perfusion gates in setBidsSiemens/Philips/GE coexist with vendor-specific
// ASL evidence (Philips aslFlags / ImageType=PERFUSION, sequence-name asl/
// pcasl) so they remain safe; the unsupported (e.g. Canon DSC) case prefers
// "Unknown/" over a misleading _asl filename.
//
// DIFFUSION is gated on `d->isDiffusion` having other corroborating evidence
// (CSA.numDti > 0 OR a real DTI structure populated by the vendor parser),
// so a bare AC=DIFFUSION without parsed gradients does NOT produce a _dwi
// file with empty .bval/.bvec.
static void setBidsFromAcquisitionContrast(struct TDICOMdata *d) {
	if (d == NULL || d->modality != kMODALITY_MR)
		return;
	const char *dataType = NULL;
	const char *modality = NULL;
	switch (d->acquisitionContrast) {
	case kMRWeightingT1:
		dataType = "anat";
		modality = "T1w";
		break;
	case kMRWeightingT2:
		dataType = "anat";
		modality = "T2w";
		break;
	case kMRWeightingPD:
		dataType = "anat";
		modality = "PDw";
		break;
	case kMRWeightingT2starw:
		dataType = "anat";
		modality = "T2starw";
		break;
	case kMRWeightingFLAIR:
		dataType = "anat";
		modality = "FLAIR";
		break;
	case kMRWeightingSTIR:
		// STIR has no canonical BIDS suffix; T2w is the closest existing match
		// (BEPs may add a dedicated STIR suffix later).
		dataType = "anat";
		modality = "T2w";
		break;
	case kMRWeightingDiffusion:
		// Require corroborating diffusion evidence: CSA.numDti gets populated
		// from every vendor path that produces real gradients (Siemens CSA,
		// Canon enhanced multi-frame, Philips PAR/REC, etc.) so it stands in
		// for "we actually parsed b-values". Otherwise a bare DIFFUSION tag
		// would produce a _dwi file with empty .bval/.bvec.
		if (d->CSA.numDti < 1)
			return;
		dataType = "dwi";
		modality = "dwi";
		break;
	case kMRWeightingTOF:
		dataType = "anat";
		modality = "angio";
		break;
	case kMRWeightingPerfusion:
		// See block comment above — not routed here. The per-vendor
		// ASL gates already handle Philips ASL alongside aslFlags/ImageType.
		return;
	default:
		return; // Unknown/Mixed/Other/Flow/Tagging — leave file in Unknown/
	}
	strcpy(d->CSA.bidsDataType, dataType);
	char *suffix = d->CSA.bidsEntitySuffix;
	size_t used = strlen(suffix);
	// snprintf gives us bounded copy + automatic NUL-termination. If used
	// already exhausts the buffer, the write is a no-op (snprintf truncates).
	if (used < kDICOMStrLarge)
		snprintf(suffix + used, kDICOMStrLarge - used, "_%s", modality);
}

// Apply BIDS-Manager-derived vendor-agnostic refinements. Runs after the
// per-vendor setBidsSiemens/Philips/GE so vendor decisions are honoured
// except where a clear text marker overrides (DWI scanner derivatives).
static void setBidsHeuristics(struct TDICOMdata *d) {
	if (d == NULL)
		return;
	if (d->modality != kMODALITY_MR)
		return;
	if (strstr(d->CSA.bidsDataType, "discard") != NULL)
		return;
	// Combine ProtocolName + SeriesDescription, lowercased, for matching.
	char nameLower[kDICOMStrLarge * 2];
	{
		char tmp[kDICOMStrLarge * 2];
		snprintf(tmp, sizeof(tmp), "%s %s", d->protocolName, d->seriesDescription);
		bidsStrLower(nameLower, tmp, sizeof(nameLower));
	}
	if (nameLower[0] == '\0')
		return;
	// (1) DWI scanner-derivative override. Tokens at word boundary force
	// the routing regardless of what the vendor heuristic chose. TENSOR
	// goes to dataTypeBIDS="derived" so the file lands under
	// derivatives/scanner/ (see setBids return-value gate). Order matters:
	// "tracew" before "trace" so the longer form wins. (Siemens derived DWI
	// maps are already classified discard/derivedDWI in setBidsSiemens via the
	// DERIVED ImageType; this token table is the vendor-agnostic fallback.)
	static const struct {
		const char *token;
		const char *suffix;
		const char *dataType;
	} kDwiDeriv[] = {
		{"colfa", "colFA", "dwi"},
		{"col_fa", "colFA", "dwi"},
		{"col-fa", "colFA", "dwi"},
		{"expadc", "expADC", "dwi"},
		{"exp_adc", "expADC", "dwi"},
		{"exp-adc", "expADC", "dwi"},
		{"tracew", "trace", "dwi"},
		{"trace", "trace", "dwi"},
		{"tensor", "TENSOR", "derived"},
		{"s0map", "S0map", "dwi"},
		{"s0_map", "S0map", "dwi"},
		{"s0-map", "S0map", "dwi"},
		{"fa", "FA", "dwi"},
		{"adc", "ADC", "dwi"},
	};
	for (size_t i = 0; i < sizeof(kDwiDeriv) / sizeof(kDwiDeriv[0]); i++) {
		if (bidsFindTokenBdy(nameLower, kDwiDeriv[i].token) != NULL) {
			snprintf(d->CSA.bidsDataType, sizeof(d->CSA.bidsDataType), "%s", kDwiDeriv[i].dataType);
			snprintf(d->CSA.bidsEntitySuffix, sizeof(d->CSA.bidsEntitySuffix), "_%s", kDwiDeriv[i].suffix);
			break;
		}
	}
	// (2) Task-name hints. Only fires for func when no _task- already known.
	// Explicit _task-<label> (word boundary) wins; else walk the curated
	// hint dict (simple substring per BIDS-Manager).
	if (strstr(d->CSA.bidsDataType, "func") != NULL && d->CSA.bidsTask[0] == '\0' &&
		strstr(d->CSA.bidsEntitySuffix, "_task-") == NULL) {
		char taskOut[kDICOMStr] = "";
		// Explicit "_task-X" or "task-X" at word boundary.
		const char *needle = "task-";
		const char *p = nameLower;
		while ((p = strstr(p, needle)) != NULL) {
			bool startOK = (p == nameLower) || bidsIsBoundary(*(p - 1));
			if (startOK) {
				const char *q = p + strlen(needle);
				size_t j = 0;
				while (j + 1 < sizeof(taskOut) &&
					   ((q[j] >= '0' && q[j] <= '9') ||
						(q[j] >= 'a' && q[j] <= 'z') ||
						(q[j] >= 'A' && q[j] <= 'Z'))) {
					taskOut[j] = q[j];
					j++;
				}
				taskOut[j] = '\0';
				if (j > 0)
					break;
			}
			p += 1;
		}
		// Fallback: curated hints dict (port of TASK_HINT_PATTERNS).
		if (taskOut[0] == '\0') {
			// Each entry: label, then a NULL-terminated list of patterns
			// and a wordBoundary flag. Drift-prone tokens (rs/exec/task/
			// motor) use bidsFindTokenBdy: "diverse" must not relabel as
			// "rest" via the bare "rs" pattern; "ep_expert_task" must not
			// relabel as "task"; "sensorimotor" must not relabel as
			// "motor". Tokens whose letters do not appear inside common
			// English words (movie, flanker, stroop, paradigm, sparse,
			// activation, nback, checkerboard) stay on plain strstr.
			static const struct {
				const char *label;
				const char *patterns[6];
				bool wordBoundary;
			} kTaskHints[] = {
				{"rest", {"rs", "rest", "resting", NULL, NULL, NULL}, true},
				{"movie", {"movie", NULL, NULL, NULL, NULL, NULL}, false},
				{"nback", {"nback", "n-back", NULL, NULL, NULL, NULL}, false},
				{"flanker", {"flanker", NULL, NULL, NULL, NULL, NULL}, false},
				{"stroop", {"stroop", NULL, NULL, NULL, NULL, NULL}, false},
				{"motor", {"motor", NULL, NULL, NULL, NULL, NULL}, true},
				{"checkerboard", {"checker", "checkerboard", NULL, NULL, NULL, NULL}, false},
				{"exec", {"exec", NULL, NULL, NULL, NULL, NULL}, true},
				{"paradigm", {"paradigm", "paradigma", NULL, NULL, NULL, NULL}, false},
				{"sparse", {"sparse", NULL, NULL, NULL, NULL, NULL}, false},
				{"activation", {"activation", NULL, NULL, NULL, NULL, NULL}, false},
				{"task", {"task", NULL, NULL, NULL, NULL, NULL}, true},
			};
			for (size_t i = 0; i < sizeof(kTaskHints) / sizeof(kTaskHints[0]); i++) {
				bool hit = false;
				for (size_t k = 0; kTaskHints[i].patterns[k] != NULL; k++) {
					const char *pat = kTaskHints[i].patterns[k];
					if (kTaskHints[i].wordBoundary) {
						if (bidsFindTokenBdy(nameLower, pat) != NULL) {
							hit = true;
							break;
						}
					} else if (strstr(nameLower, pat) != NULL) {
						hit = true;
						break;
					}
				}
				if (hit) {
					snprintf(taskOut, sizeof(taskOut), "%s", kTaskHints[i].label);
					break;
				}
			}
		}
		if (taskOut[0] != '\0')
			snprintf(d->CSA.bidsTask, sizeof(d->CSA.bidsTask), "%s", taskOut);
	}
	// (3) acq-X token extraction (word-boundary, longest wins).
	if (strstr(d->CSA.bidsEntitySuffix, "_acq-") == NULL) {
		const char *needle = "acq-";
		const char *p = nameLower;
		char best[kDICOMStr] = "";
		size_t bestLen = 0;
		while ((p = strstr(p, needle)) != NULL) {
			bool startOK = (p == nameLower) || bidsIsBoundary(*(p - 1));
			if (startOK) {
				const char *q = p + strlen(needle);
				size_t j = 0;
				char tok[kDICOMStr] = "";
				while (j + 1 < sizeof(tok) &&
					   ((q[j] >= '0' && q[j] <= '9') ||
						(q[j] >= 'a' && q[j] <= 'z') ||
						(q[j] >= 'A' && q[j] <= 'Z'))) {
					tok[j] = q[j];
					j++;
				}
				tok[j] = '\0';
				if (j > bestLen) {
					bestLen = j;
					snprintf(best, sizeof(best), "%s", tok);
				}
			}
			p += 1;
		}
		if (best[0] != '\0')
			bidsInsertEntity(d->CSA.bidsEntitySuffix, "acq", best, sizeof(d->CSA.bidsEntitySuffix));
	}
	// (4) Phase-encoding direction (AP/PA/LR/RL) — word boundary on both sides.
	if (strstr(d->CSA.bidsEntitySuffix, "_dir-") == NULL) {
		static const char *kDirs[] = {"ap", "pa", "lr", "rl", NULL};
		const char *found = NULL;
		const char *foundUpper = NULL;
		for (int i = 0; kDirs[i] != NULL; i++) {
			const char *hit = bidsFindTokenBdy(nameLower, kDirs[i]);
			if (hit != NULL && (found == NULL || hit < found)) {
				found = hit;
				foundUpper = (kDirs[i][0] == 'a')	? "AP"
							 : (kDirs[i][0] == 'p') ? "PA"
							 : (kDirs[i][0] == 'l') ? "LR"
													: "RL";
			}
		}
		if (foundUpper != NULL)
			bidsInsertEntity(d->CSA.bidsEntitySuffix, "dir", foundUpper, sizeof(d->CSA.bidsEntitySuffix));
	}
}

// Replace tab/CR/LF with space so a value can land in a single TSV cell.
static void reproinTsvField(const char *src, char *dst, size_t cap) {
	size_t j = 0;
	if (cap == 0)
		return;
	for (size_t i = 0; src != NULL && src[i] != '\0' && j + 1 < cap; i++) {
		char c = src[i];
		if (c == '\t' || c == '\r' || c == '\n')
			c = ' ';
		dst[j++] = c;
	}
	dst[j] = '\0';
}

// Append a row to <studyRoot>/.reproin_provenance.tsv recording the DICOM
// provenance of one converted series. Consumed by tools/reproinx.py to apply
// heudiconv-style cross-series fixups (e.g. __dup-NN, ses- propagation) that
// require a study-wide view the one-pass C parser does not have.
// No-op unless the filename format contains literal "%H" (ReproIn one-pass).
static void reproinAppendProvenance(const char *pathoutname, struct TDICOMdata d, struct TDCMopts opts) {
	if (strstr(opts.filename, "%H") == NULL)
		return;
	char studyRoot[PATH_MAX] = {""};
	if (strlen(opts.outdir) > 0)
		snprintf(studyRoot, sizeof(studyRoot), "%s", opts.outdir);
	char studyPath[PATH_MAX] = {""};
	if (opts.isBidsRoot) {
		snprintf(studyPath, sizeof(studyPath), "%s", opts.bidsRoot);
		reproinSanitizeProjectPath(studyPath);
	} else {
		reproinBuildStudyPath(&d, studyPath, sizeof(studyPath));
	}
	if (strlen(studyPath) > 0) {
		if (strlen(studyRoot) > 0 && studyRoot[strlen(studyRoot) - 1] != kPathSeparator &&
			strlen(studyRoot) + 1 < sizeof(studyRoot))
			strcat(studyRoot, kFileSep);
		if (strlen(studyRoot) + strlen(studyPath) + 1 < sizeof(studyRoot))
			strcat(studyRoot, studyPath);
	}
	if (strlen(studyRoot) < 1)
		return;
	// Stem relative to studyRoot (no extension — Python globs to find the
	// .nii.gz / .json / .bval / .bvec siblings).
	const char *relStem = pathoutname;
	size_t rootLen = strlen(studyRoot);
	if (strncmp(pathoutname, studyRoot, rootLen) == 0) {
		relStem = pathoutname + rootLen;
		while (*relStem == kPathSeparator || *relStem == '/')
			relStem++;
	} else {
		const char *slash = strrchr(pathoutname, kPathSeparator);
		if (slash != NULL)
			relStem = slash + 1;
	}
	char tsvPath[PATH_MAX];
	snprintf(tsvPath, sizeof(tsvPath), "%s%c.reproin_provenance.tsv", studyRoot, kPathSeparator);
	char bakPath[PATH_MAX];
	snprintf(bakPath, sizeof(bakPath), "%s.bak", tsvPath);
	if (opts.isAnonymizeBIDS)
		remove(bakPath);
	// Pre-existing TSV: refuse to mix schemas (6-col vs 10-col rows under one
	// header silently lose data when reproinx.py reads them by header name).
	// Lightweight check: peek the first line, count tabs, compare to what we
	// would write now. Mismatch -> rename the stale file so this run starts
	// fresh with the current schema. Full anonymisation removes stale files
	// instead of backing them up, so the output tree cannot retain demographics.
	bool emitDemographicsPeek = !opts.isAnonymizeBIDS;
	int expectedTabs = emitDemographicsPeek ? 10 : 5; // 11 or 6 columns
	bool schemaMismatch = false;
	FILE *peek = fopen(tsvPath, "r");
	if (peek != NULL) {
		char hdr[512] = "";
		if (fgets(hdr, sizeof(hdr), peek) != NULL) {
			int tabs = 0;
			for (const char *p = hdr; *p; ++p)
				if (*p == '\t')
					tabs++;
			if (tabs != expectedTabs)
				schemaMismatch = true;
		}
		fclose(peek);
	}
	if (schemaMismatch) {
		// Audit L1: if the rotation fails the appender would otherwise
		// silently mix new-schema rows under the stale header. Bail
		// when the OS won't let us cleanly stage the rename so the
		// caller can re-try rather than accumulating broken rows.
		if (opts.isAnonymizeBIDS) {
			if (remove(tsvPath) != 0) {
				printWarning("reproin provenance: could not remove stale %s; skipping append\n", tsvPath);
				return;
			}
		} else {
			(void)remove(bakPath); // best-effort: a prior .bak may exist
			if (rename(tsvPath, bakPath) != 0) {
				printWarning("reproin provenance: could not rotate %s -> %s; skipping append\n", tsvPath, bakPath);
				return;
			}
		}
	}
	FILE *tp = fopen(tsvPath, "a");
	if (tp == NULL)
		return;
	// PatientAge / PatientSex / StudyDate / StudyTime carry the minimum
	// heudiconv reproinx.py needs for participants.tsv (age, sex, group) plus
	// chronological subject ordering. `-ba y` (full anon) MUST scrub all four
	// from the provenance TSV so a user running `reproinx.py --anonymize`
	// (which maps to `-ba y`) actually gets a privacy-clean output tree —
	// otherwise the hidden TSV silently retains demographics the per-series
	// JSON sidecar already stripped. `-ba o` keeps these (age/sex aggregate
	// into participants.tsv; that's the whole point of the `o` mode).
	bool emitDemographics = !opts.isAnonymizeBIDS;
	if (ftell(tp) == 0) {
		if (emitDemographics)
			fprintf(tp, "StudyInstanceUID\tSeriesNumber\tProtocolName\tSeriesDescription\tStudyDescription\tOutputStem\tPatientAge\tPatientSex\tStudyDate\tStudyTime\tPatientID\n");
		else
			fprintf(tp, "StudyInstanceUID\tSeriesNumber\tProtocolName\tSeriesDescription\tStudyDescription\tOutputStem\n");
	}
	char f1[kDICOMStr], f2[kDICOMStr], f3[kDICOMStr], f4[kDICOMStr];
	char f5[PATH_MAX];
	reproinTsvField(d.studyInstanceUID, f1, sizeof(f1));
	reproinTsvField(d.protocolName, f2, sizeof(f2));
	reproinTsvField(d.seriesDescription, f3, sizeof(f3));
	reproinTsvField(d.studyDescription, f4, sizeof(f4));
	reproinTsvField(relStem, f5, sizeof(f5));
	if (emitDemographics) {
		// PatientID lives at column 11 so older 10-col readers that key on
		// header names see it as an extra field they can ignore; the
		// schema-mismatch peek above will rotate any pre-11-col TSV to .bak
		// so a fresh run can't mix old/new rows under one header. Withheld
		// in -ba y (anonymize) where the 6-col header omits the whole
		// demographics block; PatientID is the strongest identifier the
		// provenance carries and must follow the same privacy rule.
		char f6[kDICOMStr], f7[kDICOMStr], f8[kDICOMStr], f9[kDICOMStr];
		reproinTsvField(d.patientAge, f6, sizeof(f6));
		reproinTsvField(d.studyDate, f7, sizeof(f7));
		reproinTsvField(d.studyTime, f8, sizeof(f8));
		reproinTsvField(d.patientID, f9, sizeof(f9));
		char sexBuf[2] = "";
		if (d.patientSex == 'M' || d.patientSex == 'F' || d.patientSex == 'O')
			sexBuf[0] = d.patientSex;
		fprintf(tp, "%s\t%ld\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n", f1, d.seriesNum, f2, f3, f4, f5, f6, sexBuf, f7, f8, f9);
	} else {
		fprintf(tp, "%s\t%ld\t%s\t%s\t%s\t%s\n", f1, d.seriesNum, f2, f3, f4, f5);
	}
	fclose(tp);
}

// MRS VOI (volume-of-interest) 4x4 matrix (LPS->RAS), shared by the BIDS
// sidecar and the NIfTI-MRS extension. Returns false when no VOI box is present
// (`voiThickness > 0 && hasVoiCenter` — see audit 2026-06-11 M8). row1 =
// -IOP_row1*ReadoutFoV, row2 = -IOP_row2*PhaseFoV, row3 = +slice_normal*Thickness;
// LPS->RAS sign flip on rows 0/1 (incl. the slice-normal column), row 2 positive.
static bool mrsVoiMatrix(const struct TDICOMdata *d, double m[4][4]) {
	if (!(d->voiThickness > 0.0f && d->hasVoiCenter))
		return false;
	double r1x = d->orient[1], r1y = d->orient[2], r1z = d->orient[3];
	double r2x = d->orient[4], r2y = d->orient[5], r2z = d->orient[6];
	double n1 = sqrt(r1x * r1x + r1y * r1y + r1z * r1z);
	double n2 = sqrt(r2x * r2x + r2y * r2y + r2z * r2z);
	if (n1 > 0.001) { r1x /= n1; r1y /= n1; r1z /= n1; }
	if (n2 > 0.001) { r2x /= n2; r2y /= n2; r2z /= n2; }
	double sn_x = r1y * r2z - r1z * r2y;
	double sn_y = r1z * r2x - r1x * r2z;
	double sn_z = r1x * r2y - r1y * r2x;
	double phaseFov = d->voiPhaseFoV > 0.0f ? d->voiPhaseFoV : d->voiThickness;
	double readFov = d->voiReadoutFoV > 0.0f ? d->voiReadoutFoV : d->voiThickness;
	m[0][0] = -r1x * readFov; m[0][1] = -r2x * phaseFov; m[0][2] = -sn_x * d->voiThickness; m[0][3] = -(double)d->voiCenterLPS[0];
	m[1][0] = -r1y * readFov; m[1][1] = -r2y * phaseFov; m[1][2] = -sn_y * d->voiThickness; m[1][3] = -(double)d->voiCenterLPS[1];
	m[2][0] = r1z * readFov; m[2][1] = r2z * phaseFov; m[2][2] = sn_z * d->voiThickness; m[2][3] = (double)d->voiCenterLPS[2];
	m[3][0] = m[3][1] = m[3][2] = 0.0; m[3][3] = 1.0;
	return true;
}

// DICOM CIELab (PS3.3 C.10.7.1.1: L* 0..100, a*/b* -128..127, each scaled to 0..65535) to sRGB, D65 white
static void segLab2RGB(const uint16_t lab[3], int rgb[3]) {
	double fy = (lab[0] * 100.0 / 65535.0 + 16.0) / 116.0;
	double f[3] = {fy + (lab[1] * 255.0 / 65535.0 - 128.0) / 500.0, fy, fy - (lab[2] * 255.0 / 65535.0 - 128.0) / 200.0};
	const double white[3] = {0.950456, 1.0, 1.088754};
	double xyz[3];
	for (int i = 0; i < 3; i++)
		xyz[i] = white[i] * ((f[i] > 6.0 / 29.0) ? f[i] * f[i] * f[i] : (108.0 / 841.0) * (f[i] - 4.0 / 29.0));
	const double m[3][3] = {{3.2404542, -1.5371385, -0.4985314}, {-0.9692660, 1.8760108, 0.0415560}, {0.0556434, -0.2040259, 1.0572252}};
	for (int i = 0; i < 3; i++) {
		double c = m[i][0] * xyz[0] + m[i][1] * xyz[1] + m[i][2] * xyz[2];
		c = (c <= 0.0031308) ? 12.92 * c : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
		rgb[i] = (int)round(255.0 * fmin(fmax(c, 0.0), 1.0));
	}
}

// "Segments" sidecar table: label value = segment number
static void json_Segments(FILE *fp, const struct TSEG *seg) {
	fprintf(fp, "\t\"Segments\": [");
	const char *codeKey[3] = {"SegmentedPropertyCategoryCode", "SegmentedPropertyTypeCode", "SegmentedPropertyTypeModifierCode"};
	for (int i = 0; i < seg->nItem; i++) {
		const struct TSegItem *it = &seg->item[i];
		fprintf(fp, "%s\n\t\t{ \"LabelValue\": %d, \"SegmentNumber\": %d", i ? "," : "", it->num, it->num);
		json_Str(fp, ", \"SegmentLabel\": \"%s\"", (char *)it->label);
		if (it->lab[0] || it->lab[1] || it->lab[2]) {
			int rgb[3];
			segLab2RGB(it->lab, rgb);
			fprintf(fp, ", \"RGB\": [%d, %d, %d]", rgb[0], rgb[1], rgb[2]);
		}
		for (int c = 0; c < 3; c++) {
			if (!it->code[c][0][0])
				continue;
			fprintf(fp, ", \"%s\": {", codeKey[c]);
			json_Str(fp, "\"CodeValue\": \"%s\"", (char *)it->code[c][0]);
			json_Str(fp, ", \"CodingSchemeDesignator\": \"%s\"", (char *)it->code[c][1]);
			json_Str(fp, ", \"CodeMeaning\": \"%s\"", (char *)it->code[c][2]);
			fprintf(fp, "}");
		}
		fprintf(fp, " }");
	}
	fprintf(fp, "\n\t],\n");
}

static int nii_SaveBIDSX(char pathoutname[], struct TDICOMdata d, struct TDCMopts opts, struct nifti_1_header *h, const char *filename, struct TDTI4D *dti4D, const struct TSEG *seg = NULL, const float *slicePositions = NULL, int nSlicePositions = 0) {
	// https://docs.google.com/document/d/1HFUkAEE-pB-angVcYe6pf_-fVf4sCpOHKesUvfb8Grc/edit#
	//  Generate Brain Imaging Data Structure (BIDS) info
	//  sidecar JSON file (with the same filename as the .nii.gz file, but with .json extension).
	//  we will use %g for floats since exponents are allowed
	//  we will not set the locale, so decimal separator is always a period, as required
	//  https://www.ietf.org/rfc/rfc4627.txt
	if ((!opts.isCreateBIDS) && (opts.isOnlyBIDS))
		printMessage("Input-only mode: no BIDS/NIfTI output generated for '%s'\n", pathoutname);
	if (!opts.isCreateBIDS)
		return EXIT_SUCCESS;
	char txtname[2048] = {""};
	strcpy(txtname, pathoutname);
	strcat(txtname, ".json");
#ifdef USING_R
	FILE *fp = NULL;
	if (opts.isImageInMemory) {
		ImageList *images = (ImageList *)opts.imageList;
		fp = images->jsonHandle();
	}
	if (fp == NULL)
		fp = fopen(txtname, "w");
#else
	FILE *fp = fopen(txtname, "w");
#endif
	if (fp == NULL) {
		printError("Unable to write BIDS sidecar %s\n", txtname);
		return EXIT_FAILURE;
	}
	fprintf(fp, "{\n");
	switch (d.modality) {
	case kMODALITY_RTDOSE:
		fprintf(fp, "\t\"Modality\": \"RTDOSE\",\n");
		break;
	case kMODALITY_MG:
		fprintf(fp, "\t\"Modality\": \"MG\",\n");
		break;
	case kMODALITY_CR:
		fprintf(fp, "\t\"Modality\": \"CR\",\n");
		break;
	case kMODALITY_CT:
		fprintf(fp, "\t\"Modality\": \"CT\",\n");
		break;
	case kMODALITY_MR:
		fprintf(fp, "\t\"Modality\": \"MR\",\n");
		break;
	case kMODALITY_PT:
		fprintf(fp, "\t\"Modality\": \"PT\",\n");
		break;
	case kMODALITY_US:
		fprintf(fp, "\t\"Modality\": \"US\",\n");
		break;
	case kMODALITY_SEG:
		fprintf(fp, "\t\"Modality\": \"SEG\",\n");
		break;
	};
	// attempt to determine BIDS sequence type
	/*(0018,0024) SequenceName
ep_b: dwi
epfid2d: perf
epfid2d: bold
epfid3d1_15: swi
epse2d: dwi (when b-vals specified)
epse2d: fmap (spin echo, e.g. TOPUP, nb could also be extra B=0 for DWI sequence)
fl2d: localizer
fl3d1r_t: angio
fl3d1r_tm: angio
fl3d1r: angio
fl3d1r: swi
fl3d1r: ToF
fm2d: fmap (gradient echo, e.g. FUGUE)
spc3d: T2
spcir: flair (dark fluid)
spcR: PD
tfl3d: T1
tfl_me3d5_16ns: T1 (ME-MPRAGE)
tir2d: flair
tse2d: PD
tse2d: T2
tse3d: T2*/
	/*
	if (d.manufacturer == kMANUFACTURER_SIEMENS) {
		#define kLabel_UNKNOWN 0
		#define kLabel_T1w 1
		#define kLabel_T2w 2
		#define kLabel_bold 3
		#define kLabel_perf 4
		#define kLabel_dwi 5
		#define kLabel_fieldmap 6
		int iLabel = kLabel_UNKNOWN;
		if (d.CSA.numDti > 1) iLabel = kLabel_dwi;
		//if ((iLabel == kLabel_UNKNOWN) && (d.is2DAcq))
		//if ((iLabel == kLabel_UNKNOWN) && (d.is3DAcq))
		if (iLabel != kLabel_UNKNOWN) {
			char tLabel[20] = {""};
			if (iLabel == kLabel_dwi) strcat (tLabel,"dwi");
			json_Str(fp, "\t\"ModalityLabel\": \"%s\",\n", tLabel);
		}
	}*/
	// report vendor
	if (d.fieldStrength > 0.0)
		fprintf(fp, "\t\"MagneticFieldStrength\": %g,\n", d.fieldStrength);
	// Imaging Frequency (0018,0084) can be useful https://support.brainvoyager.com/brainvoyager/functional-analysis-preparation/29-pre-processing/78-epi-distortion-correction-echo-spacing-and-bandwidth
	//  however, UIH stores 128176031 not 128.176031 https://github.com/rordenlab/dcm2niix/issues/225
	if ((d.imagingFrequency < 9000000.0) && (d.imagingFrequency > 0.0))
		fprintf(fp, "\t\"ImagingFrequency\": %.10g,\n", d.imagingFrequency);
	switch (d.manufacturer) {
	case kMANUFACTURER_BRUKER:
		fprintf(fp, "\t\"Manufacturer\": \"Bruker\",\n");
		break;
	case kMANUFACTURER_SIEMENS:
		fprintf(fp, "\t\"Manufacturer\": \"Siemens\",\n");
		break;
	case kMANUFACTURER_GE:
		fprintf(fp, "\t\"Manufacturer\": \"GE\",\n");
		break;
	case kMANUFACTURER_PHILIPS:
		fprintf(fp, "\t\"Manufacturer\": \"Philips\",\n");
		break;
	case kMANUFACTURER_TOSHIBA:
		fprintf(fp, "\t\"Manufacturer\": \"Toshiba\",\n");
		break;
	case kMANUFACTURER_CANON:
		fprintf(fp, "\t\"Manufacturer\": \"Canon\",\n");
		break;
	case kMANUFACTURER_MEDISO:
		fprintf(fp, "\t\"Manufacturer\": \"Mediso\",\n");
		break;
	case kMANUFACTURER_HITACHI:
		fprintf(fp, "\t\"Manufacturer\": \"Hitachi\",\n");
		break;
	case kMANUFACTURER_UIH:
		fprintf(fp, "\t\"Manufacturer\": \"UIH\",\n");
		break;
	case kMANUFACTURER_MRSOLUTIONS:
		fprintf(fp, "\t\"Manufacturer\": \"MRSolutions\",\n");
		break;
	case kMANUFACTURER_HYPERFINE:
		fprintf(fp, "\t\"Manufacturer\": \"Hyperfine\",\n");
		break;
	case kMANUFACTURER_ELEKTA:
		fprintf(fp, "\t\"Manufacturer\": \"Elekta\",\n");
		break;
	case kMANUFACTURER_VARIAN:
		fprintf(fp, "\t\"Manufacturer\": \"Varian\",\n");
		break;
	case kMANUFACTURER_HOLOGIC:
		fprintf(fp, "\t\"Manufacturer\": \"Hologic\",\n");
		break;
	case kMANUFACTURER_LEICA:
		fprintf(fp, "\t\"Manufacturer\": \"Leica\",\n");
		break;
	};
	// if (d.epiVersionGE == 0)
	//	fprintf(fp, "\t\"PulseSequenceName\": \"epi\",\n");
	// if (d.epiVersionGE == 1)
	//	fprintf(fp, "\t\"PulseSequenceName\": \"epiRT\",\n");
	if (d.internalepiVersionGE == 1)
		fprintf(fp, "\t\"InternalPulseSequenceName\": \"EPI\",\n");
	if (d.internalepiVersionGE == 2)
		fprintf(fp, "\t\"InternalPulseSequenceName\": \"EPI2\",\n");
	// GE pepolar with phase encoding direction reversed within a series
	// if (d.epiVersionGE >= kGE_EPI_PEPOLAR_FWD)
	//	printWarning("Validate results for custom ABCD GE pepolar sequence\n");
	json_Str(fp, "\t\"ManufacturersModelName\": \"%s\",\n", d.manufacturersModelName);
	json_Str(fp, "\t\"InstitutionName\": \"%s\",\n", d.institutionName);
	// BIDS recommends InstitutionalDepartmentName; Siemens XA60 leaves the DICOM tag empty. Emit "None" when absent so the validator's recommendation is satisfied (honest absence, matching the MatrixCoilMode "None" convention).
	if (strlen(d.institutionalDepartmentName) > 0)
		json_Str(fp, "\t\"InstitutionalDepartmentName\": \"%s\",\n", d.institutionalDepartmentName);
	else
		fprintf(fp, "\t\"InstitutionalDepartmentName\": \"None\",\n");
	json_Str(fp, "\t\"InstitutionAddress\": \"%s\",\n", d.institutionAddress);
	json_Str(fp, "\t\"DeviceSerialNumber\": \"%s\",\n", d.deviceSerialNumber);
	json_Str(fp, "\t\"StationName\": \"%s\",\n", d.stationName);
	if (!opts.isAnonymizeBIDS) {
		// Non-PII random UIDs and StudyID — emitted whenever the user disables
		// full anonymisation. Stripped only in `-ba y` (full anon) mode; kept
		// in `-ba n` and `-ba o`.
		json_Str(fp, "\t\"SeriesInstanceUID\": \"%s\",\n", d.seriesInstanceUID);
		json_Str(fp, "\t\"StudyInstanceUID\": \"%s\",\n", d.studyInstanceUID);
		json_Str(fp, "\t\"StudyID\": \"%s\",\n", d.studyID);
		json_Str(fp, "\t\"FrameOfReferenceUID\": \"%s\",\n", d.frameOfReferenceUID);
		if (d.modality == kMODALITY_SEG) // lets a viewer check the SEG belongs to the image it overlays
			json_StrList(fp, "ReferencedSeriesInstanceUID", d.referencedSeriesUID);
	}
	if (!opts.isAnonymizeBIDS && !opts.isOmitPiiBIDS) {
		// Patient-identifying block: only emitted under `-ba n` (no anon).
		// `-ba o` strips this block but keeps AcquisitionDateTime, giving
		// downstream tooling a privacy-preserving middle ground.
		json_Str(fp, "\t\"ReferringPhysicianName\": \"%s\",\n", d.referringPhysicianName);
		json_Str(fp, "\t\"PatientName\": \"%s\",\n", d.patientName);
		json_Str(fp, "\t\"PatientID\": \"%s\",\n", d.patientID);
		json_Str(fp, "\t\"AccessionNumber\": \"%s\",\n", d.accessionNumber);
		if (strlen(d.patientBirthDate) == 8) { // DICOM DA YYYYMMDD -> ISO 8601 "YYYY-MM-DD"
			int ayear, amonth, aday;
			sscanf(d.patientBirthDate, "%4d%2d%2d", &ayear, &amonth, &aday);
			fprintf(fp, "\t\"PatientBirthDate\": ");
			fprintf(fp, (ayear >= 0 && ayear <= 9999) ? "\"%4d" : "\"%+4d", ayear);
			fprintf(fp, "-%02d-%02d\",\n", amonth, aday);
		}
		if (d.patientSex != '?')
			fprintf(fp, "\t\"PatientSex\": \"%c\",\n", d.patientSex);
		json_Float(fp, "\t\"PatientSize\": %g,\n", d.patientSize);
		json_Float(fp, "\t\"PatientWeight\": %g,\n", d.patientWeight);
		// d.patientBirthDate //convert from DICOM YYYYMMDD to JSON
		// d.patientAge //4-digit Age String: nnnD, nnnW, nnnM, nnnY;
		// issue 763 following BIDS standard, unit for Age is YEARS
		int ageLen = strlen(d.patientAge);
		if ((ageLen > 1) && (d.patientAge[ageLen - 1] == 'Y')) {
			char ageStr[kDICOMStr];
			strcpy(ageStr, d.patientAge);
			ageStr[ageLen - 1] = '\0';
			fprintf(fp, "\t\"PatientAge\": %d,\n", atoi(ageStr));
		}
	}
	if (d.isQuadruped)
		json_Bool(fp, "\t\"Quadruped\": %s,\n", true);				   // BIDS suggests 0018,9020 but Siemens V-series do not populate this, alternatives are CSA or (0018,0021) CS [SK\MTC\SP]
	json_Str(fp, "\t\"BodyPart\": \"%s\",\n", d.bodyPartExamined);	   // renamed to match BIDS https://bids-specification.readthedocs.io/en/stable/modality-specific-files/positron-emission-tomography.html
	json_Str(fp, "\t\"PatientPosition\": \"%s\",\n", d.patientOrient); // 0018,5100 = PatientPosition in DICOM
	json_Str(fp, "\t\"ContrastBolusIngredient\": \"%s\",\n", d.contrastBolusIngredient);
	json_Str(fp, "\t\"ProcedureStepDescription\": \"%s\",\n", d.procedureStepDescription);
	json_Str(fp, "\t\"SoftwareVersions\": \"%s\",\n", d.softwareVersions);
	// json_Str(fp, "\t\"MRAcquisitionType\": \"%s\",\n", d.mrAcquisitionType);
	if (d.is2DAcq)
		fprintf(fp, "\t\"MRAcquisitionType\": \"2D\",\n");
	if (d.is3DAcq)
		fprintf(fp, "\t\"MRAcquisitionType\": \"3D\",\n");
	json_Str(fp, "\t\"StudyDescription\": \"%s\",\n", d.studyDescription);
	json_Str(fp, "\t\"SeriesDescription\": \"%s\",\n", d.seriesDescription);
	json_Str(fp, "\t\"ProtocolName\": \"%s\",\n", d.protocolName);
	// BIDS-MRS owns ScanningSequence for MRS files (constrained vocab:
	// "SVS" / "MRSI" / "Unlocalized MRS"). Skip the DICOM-CS emission here
	// so the MRS block below is the sole writer of that key.
	if (!d.isMRS)
		json_Str(fp, "\t\"ScanningSequence\": \"%s\",\n", d.scanningSequence);
	json_Str(fp, "\t\"SequenceVariant\": \"%s\",\n", d.sequenceVariant);
#ifndef myDisablePulseSequenceType
	// BIDS PulseSequenceType (Recommended). Spec examples mix vendor jargon ("SPGR", "MPRAGE") with acquisition-class names ("Gradient Echo EPI"); we prefer the class name and only use marketing labels where SequenceVariant flags make them unambiguous. SequenceVariant is a DICOM CS multi-value field delimited by '\\'; isSP anchors to "\\SP" to avoid the OSP (oversampling phase) substring false positive. Define myDisablePulseSequenceType to suppress.
	{
		const char *pulseSequenceType = NULL;
		bool isEPI = (strstr(d.scanningSequence, "EP") != NULL);
		bool isGRE = (strstr(d.scanningSequence, "GR") != NULL);
		bool isSEScan = (strstr(d.scanningSequence, "SE") != NULL);
		bool isIRScan = (strstr(d.scanningSequence, "IR") != NULL);
		bool isMP = (strstr(d.sequenceVariant, "MP") != NULL); // MP is not a substring of any other Siemens variant (SK/MTC/OSP/SP/SS/TRSS/NONE), so unanchored strstr is safe
		// SP is contained in OSP (oversampling phase). Match SP at every legal token position: leading (start of field), middle/trailing (delimited by backslash), or sole value
		bool isSP = (strncmp(d.sequenceVariant, "SP\\", 3) == 0) ||
					(strcmp(d.sequenceVariant, "SP") == 0) ||
					(strstr(d.sequenceVariant, "\\SP") != NULL);
		bool isMB = (d.CSA.multiBandFactor > 1);
		if (isEPI) {
			if (isMB && isSEScan)
				pulseSequenceType = "Multiband Spin Echo EPI";
			else if (isMB)
				pulseSequenceType = "Multiband Gradient Echo EPI";
			else if (isSEScan)
				pulseSequenceType = "Spin Echo EPI";
			else
				pulseSequenceType = "Gradient Echo EPI";
		} else if (isGRE) {
			if (isMP && isIRScan)
				pulseSequenceType = "MPRAGE";
			else if (isSP)
				pulseSequenceType = "Spoiled Gradient Echo";
			else
				pulseSequenceType = "Gradient Echo";
		} else if (isSEScan) {
			if (isIRScan)
				pulseSequenceType = "Inversion Recovery Spin Echo";
			else
				pulseSequenceType = "Spin Echo";
		}
		if (pulseSequenceType != NULL)
			fprintf(fp, "\t\"PulseSequenceType\": \"%s\",\n", pulseSequenceType);
	}
#endif
	json_Str(fp, "\t\"ScanOptions\": \"%s\",\n", d.scanOptions);
	if (strlen(d.sequenceName) < 1) {
		// XA60 fMRI populates (0018,9005) PulseSequenceName but not (0018,0024) SequenceName;
		// promote PulseSequenceName so BIDS validator's recommended SequenceName is satisfied.
		json_Str(fp, "\t\"SequenceName\": \"%s\",\n", d.pulseSequenceName);
	} else {
		json_Str(fp, "\t\"SequenceName\": \"%s\",\n", d.sequenceName);
		json_Str(fp, "\t\"PulseSequenceName\": \"%s\",\n", d.pulseSequenceName);
	}
	if (strlen(d.imageType) > 0) {
		fprintf(fp, "\t\"ImageType\": [\"");
		bool isSep = false;
		for (size_t i = 0; i < strlen(d.imageType); i++) {
			if (d.imageType[i] != '_') {
				if (isSep)
					fprintf(fp, "\", \"");
				isSep = false;
				fprintf(fp, "%c", d.imageType[i]);
			} else
				isSep = true;
		}
		// issue881 Philips enhanced includes magnitude and Hz images into one file
		bool isHz = d.isHasReal && d.isRealIsPhaseMapHz;
		// n.b. issue881 alias `M` does not prevent appending `MAGNITUDE`
		if ((!isHz) && (d.isHasMagnitude) && (strstr(d.imageType, "_MAGNITUDE_") == NULL))
			fprintf(fp, "\", \"MAGNITUDE");
		if ((!isHz) && (d.isHasPhase) && (strstr(d.imageType, "_PHASE_") == NULL))
			fprintf(fp, "\", \"PHASE");
		if ((!isHz) && (d.isHasReal) && (strstr(d.imageType, "_REAL_") == NULL))
			fprintf(fp, "\", \"REAL");
		if ((!isHz) && (d.isHasImaginary) && (strstr(d.imageType, "_IMAGINARY_") == NULL))
			fprintf(fp, "\", \"IMAGINARY");
		if ((isHz) && ((strstr(d.imageType, "_FIELDMAPHZ_") == NULL)))
			fprintf(fp, "\", \"FIELDMAPHZ");
		if (d.dixonType != kDIXON_NONE) {
			const char *dixonTag[] = {"", "WATER", "FAT", "IN_PHASE", "OUT_OF_PHASE"}; // kDIXON_* order
			char token[20];
			snprintf(token, sizeof(token), "_%s_", dixonTag[d.dixonType]);
			if (strstr(d.imageType, token) == NULL)
				fprintf(fp, "\", \"%s", dixonTag[d.dixonType]);
		}
		fprintf(fp, "\"],\n");
	}
	if (strlen(d.imageTypeText) > 0) {
		fprintf(fp, "\t\"ImageTypeText\": [\"");
		bool isSep = false;
		for (size_t i = 0; i < strlen(d.imageTypeText); i++) {
			if (d.imageTypeText[i] != '_') {
				if (isSep)
					fprintf(fp, "\", \"");
				isSep = false;
				fprintf(fp, "%c", d.imageTypeText[i]);
			} else
				isSep = true;
		}
		fprintf(fp, "\"],\n");
	}
	if ((strstr(d.imageTypeText, "_DIS2D") != NULL) || (strstr(d.imageType, "_DIS2D") != NULL) ||
		(strstr(d.imageTypeText, "_DIS3D") != NULL) || (strstr(d.imageType, "_DIS3D") != NULL))
		fprintf(fp, "\t\"NonlinearGradientCorrection\": true,\n");
	if ((strstr(d.imageTypeText, "_ND") != NULL) || (strstr(d.imageType, "_ND") != NULL) ||
		(strstr(d.imageTypeText, "_ND") != NULL) || (strstr(d.imageType, "_ND") != NULL))
		fprintf(fp, "\t\"NonlinearGradientCorrection\": false,\n");
	if (d.isDerived) // DICOM is derived image or non-spatial file (sounds, etc)
		fprintf(fp, "\t\"RawImage\": false,\n");
	json_StrList(fp, "DeidentificationMethod", d.deidentificationMethod);
	if (d.deID_CS_n > 0) {
		// Issue #877: emit DeidentificationMethodCodeSequence from the strings
		// already captured on TDICOMdata during the initial parse. The previous
		// implementation re-read the source DICOM via readDICOMv here, which
		// pushed the call chain past the macOS 8 MB main-thread stack on real
		// deident data (readDICOMx alone has a ~1.5 MB stack frame). The strings
		// now live on d.deID_CS[] so the sidecar writer is allocation-free.
		fprintf(fp, "\t\"DeidentificationMethodCodeSequence\": [ \n");
		for (int i = 0; i < d.deID_CS_n && i < MAX_DEID_CS; i++) {
			fprintf(fp, "\t  { \n");
			json_Str(fp, "\t\t\"CodeValue\": \"%s\",\n", d.deID_CS[i].CodeValue);
			json_Str(fp, "\t\t\"CodingSchemeDesignator\": \"%s\",\n", d.deID_CS[i].CodingSchemeDesignator);
			json_Str(fp, "\t\t\"CodingSchemeVersion\": \"%s\",\n", d.deID_CS[i].CodingSchemeVersion);
			json_Str(fp, "\t\t\"CodeMeaning\": \"%s\"\n", d.deID_CS[i].CodeMeaning);
			if (i + 1 < d.deID_CS_n)
				fprintf(fp, "\t  },\n");
			else
				fprintf(fp, "\t  }\n");
		}
		fprintf(fp, "\t],\n");
	} // d.deID_CS_n > 0
	if (d.seriesNum > 0)
		fprintf(fp, "\t\"SeriesNumber\": %ld,\n", d.seriesNum);
	// Chris Gorgolewski: BIDS standard specifies ISO8601 date-time format (Example: 2016-07-06T12:49:15.679688)
	// Lines below directly save DICOM values
	if (d.acquisitionTime > 0.0 && d.acquisitionDate > 0.0) {
		long acquisitionDate = d.acquisitionDate;
		double acquisitionTime = d.acquisitionTime;
		char acqDateTimeBuf[64];
		// snprintf(acqDateTimeBuf, sizeof acqDateTimeBuf, "%+08ld%+08f", acquisitionDate, acquisitionTime);
		snprintf(acqDateTimeBuf, sizeof acqDateTimeBuf, "%+08ld%+013.5f", acquisitionDate, acquisitionTime); // CR 20170404 add zero pad so 1:23am appears as +012300.00000 not +12300.00000
		// printMessage("acquisitionDateTime %s\n",acqDateTimeBuf);
		int ayear, amonth, aday, ahour, amin;
		double asec;
		int count = 0;
		sscanf(acqDateTimeBuf, "%5d%2d%2d%3d%2d%lf%n", &ayear, &amonth, &aday, &ahour, &amin, &asec, &count); // CR 20170404 %lf not %f for double precision
		// printf("-%02d-%02dT%02d:%02d:%02.6f\",\n", amonth, aday, ahour, amin, asec);
		// PET AcquisitionTime is emitted in the PET block (with SeriesTime, ~L2547);
		// skip it here to avoid double emission and to keep PET AcquisitionDateTime
		// suppressed (issue983).
		if ((count) && (d.modality != kMODALITY_PT)) { // ISO 8601 specifies a sign must exist for distant years.
			// report time of the day only format, https://www.cs.tut.fi/~jkorpela/iso8601.html
			// %09.6f gives zero-padded "06.647500"; %02.6f only sets total
			// minimum width (always exceeded), leaving "6.647500" — which
			// breaks ISO 8601 readers and trips BIDS validator ACQTIME_FMT.
			fprintf(fp, "\t\"AcquisitionTime\": \"%02d:%02d:%09.6f\",\n", ahour, amin, asec);
			// report date and time together
			if (!opts.isAnonymizeBIDS) {
				fprintf(fp, "\t\"AcquisitionDateTime\": ");
				fprintf(fp, (ayear >= 0 && ayear <= 9999) ? "\"%4d" : "\"%+4d", ayear);
				fprintf(fp, "-%02d-%02dT%02d:%02d:%09.6f\",\n", amonth, aday, ahour, amin, asec);
			}
		} // if (count)
	} // if acquisitionTime and acquisitionDate recorded
	// if (d.acquisitionTime > 0.0) fprintf(fp, "\t\"AcquisitionTime\": %f,\n", d.acquisitionTime );
	// if (d.acquisitionDate > 0.0) fprintf(fp, "\t\"AcquisitionDate\": %8.0f,\n", d.acquisitionDate );
	if (d.acquNum > 0)
		fprintf(fp, "\t\"AcquisitionNumber\": %d,\n", d.acquNum);
	bool maskComments = (strlen(opts.imageComments) == 1) && (opts.imageComments[0] == '\t');
	if (!maskComments) {
		json_Str(fp, "\t\"ImageComments\": \"%s\",\n", d.imageComments);
		json_Str(fp, "\t\"ConversionComments\": \"%s\",\n", opts.imageComments);
	}
	// if conditionals: the following values are required for DICOM MRI, but not available for CT
	json_Float(fp, "\t\"TriggerDelayTime\": %g,\n", d.triggerDelayTime);
	if (d.RWVScale != 0) {
		fprintf(fp, "\t\"PhilipsRWVSlope\": %g,\n", d.RWVScale);
		fprintf(fp, "\t\"PhilipsRWVIntercept\": %g,\n", d.RWVIntercept);
	}
	if ((!d.isScaleVariesEnh) && (d.intenScalePhilips != 0) && (d.manufacturer == kMANUFACTURER_PHILIPS)) { // for details, see PhilipsPrecise()
		fprintf(fp, "\t\"PhilipsRescaleSlope\": %g,\n", d.intenScale);
		fprintf(fp, "\t\"PhilipsRescaleIntercept\": %g,\n", d.intenIntercept);
		fprintf(fp, "\t\"PhilipsScaleSlope\": %g,\n", d.intenScalePhilips);
		fprintf(fp, "\t\"UsePhilipsFloatNotDisplayScaling\": %d,\n", opts.isPhilipsFloatNotDisplayScaling);
	}
	// https://bids-specification--622.org.readthedocs.build/en/622/04-modality-specific-files/01-magnetic-resonance-imaging-data.html#case-3-direct-field-mapping
	if ((d.isRealIsPhaseMapHz) && ((d.manufacturer == kMANUFACTURER_GE) || (d.isHasReal)))
		fprintf(fp, "\t\"Units\": \"Hz\",\n");
	// PET ISOTOPE MODULE ATTRIBUTES
	json_Str(fp, "\t\"TracerName\": \"%s\",\n", d.radiopharmaceutical);
	json_Str(fp, "\t\"TracerRadionuclide\": \"%s\",\n", d.tracerRadionuclide);
	json_Float(fp, "\t\"RadionuclidePositronFraction\": %g,\n", d.radionuclidePositronFraction);
	// BIDS InjectedRadioactivity is MBq; DICOM (0018,1074) RadionuclideTotalDose is Bq
	json_Float(fp, "\t\"InjectedRadioactivity\": %.8g,\n", d.radionuclideTotalDose / 1.0e6);
	if (d.radionuclideTotalDose > 0.0)
		fprintf(fp, "\t\"InjectedRadioactivityUnits\": \"MBq\",\n");
	// (0018,1077) -> BIDS MolarActivity (molar Bq/umol, not mass-based SpecificRadioactivity)
	json_Float(fp, "\t\"MolarActivity\": %.9g,\n", d.radiopharmaceuticalSpecificActivity);
	if (d.radiopharmaceuticalSpecificActivity > 0.0)
		fprintf(fp, "\t\"MolarActivityUnits\": \"Bq/umol\",\n");
	json_Float(fp, "\t\"InjectedVolume\": %g,\n", d.injectedVolume);

	json_Float(fp, "\t\"RadionuclideHalfLife\": %g,\n", d.radionuclideHalfLife);
	json_Float(fp, "\t\"DoseCalibrationFactor\": %.8g,\n", d.doseCalibrationFactor);
	json_Float(fp, "\t\"IsotopeHalfLife\": %g,\n", d.ecat_isotope_halflife);
	json_Float(fp, "\t\"Dosage\": %g,\n", d.ecat_dosage);
	json_Str(fp, "\t\"ConvolutionKernel\": \"%s\",\n", d.convolutionKernel);
	json_Str(fp, "\t\"Units\": \"%s\",\n", d.unitsPT); // https://github.com/bids-standard/bids-specification/pull/773
	json_Str(fp, "\t\"DecayCorrection\": \"%s\",\n", d.decayCorrection);
	json_Str(fp, "\t\"AttenuationCorrectionMethod\": \"%s\",\n", d.attenuationCorrectionMethod);
	// BIDS "AttenuationCorrection" expects a method token (e.g. "measured");
	// Siemens packs additional detail after a comma (e.g. "measured,AC_CT_Brain")
	// so keep the full string in AttenuationCorrectionMethod above and emit the
	// pre-comma token here.
	char attenBIDS[kDICOMStr];
	snprintf(attenBIDS, sizeof(attenBIDS), "%s", d.attenuationCorrectionMethod);
	char *commaAt = strchr(attenBIDS, ',');
	if (commaAt != NULL)
		*commaAt = '\0';
	json_Str(fp, "\t\"AttenuationCorrection\": \"%s\",\n", attenBIDS); // BIDS PET spelling
	json_Str(fp, "\t\"RandomsCorrectionMethod\": \"%s\",\n", d.randomsCorrectionMethod);
	json_Str(fp, "\t\"ScatterCorrectionMethod\": \"%s\",\n", d.scatterCorrectionMethod);
	json_Str(fp, "\t\"ReconstructionMethod\": \"%s\",\n", d.reconstructionMethod);

	// START issue 802
	char reconMethodName[kDICOMStrLarge] = "";
	// start of autogenerated text
	if (strstr(d.reconstructionMethod, "PSF+TOF3i21s"))
		strcpy(reconMethodName, "Point-Spread Function + Time Of Flight");
	else if (strstr(d.reconstructionMethod, "PSF TOF 3D OSEM"))
		strcpy(reconMethodName, "Point-Spread Function 3D Time Of Flight");
	else if (strstr(d.reconstructionMethod, "OP-OSEM"))
		strcpy(reconMethodName, "Ordinary Poisson - Ordered Subset Expectation Maximization");
	else if (strstr(d.reconstructionMethod, "OSEM3D-OP-PSF"))
		strcpy(reconMethodName, "Ordinary Poisson 3D Ordered Subset Expectation Maximization + Point-Spread Function");
	else if (strstr(d.reconstructionMethod, "LOR-RAMLA"))
		strcpy(reconMethodName, "Line Of Response - Row Action Maximum Likelihood");
	else if (strstr(d.reconstructionMethod, "3D-RAMLA"))
		strcpy(reconMethodName, "3D Row Action Maximum Likelihood");
	else if (strstr(d.reconstructionMethod, "3DRP"))
		strcpy(reconMethodName, "3DRP");
	else if (strstr(d.reconstructionMethod, "3D Kinahan-Rogers"))
		strcpy(reconMethodName, "3D Kinahan-Rogers");
	// end of autogenerated text
	if (strlen(reconMethodName) < 1) {
		if (strstr(d.reconstructionMethod, "OSEM"))
			strcat(reconMethodName, "Ordered Subset Expectation Maximization ");
		else if (strstr(d.reconstructionMethod, "OS"))
			strcat(reconMethodName, "Ordered Subset ");
		if (strstr(d.reconstructionMethod, "LOR"))
			strcat(reconMethodName, "Line Of Response ");
		if (strstr(d.reconstructionMethod, "RAMLA"))
			strcat(reconMethodName, "Row Action Maximum Likelihood ");
		if (strstr(d.reconstructionMethod, "OP"))
			strcat(reconMethodName, "Ordinary Poisson ");
		if (strstr(d.reconstructionMethod, "PSF"))
			strcat(reconMethodName, "Point-Spread Function modelling ");
		if (strstr(d.reconstructionMethod, "TOF"))
			strcat(reconMethodName, "Time Of Flight ");
		if (strstr(d.reconstructionMethod, "TF"))
			strcat(reconMethodName, "Time Of Flight ");
		if (strstr(d.reconstructionMethod, "VPHD"))
			strcat(reconMethodName, "VUE Point HD ");
		else if (strstr(d.reconstructionMethod, "VPHD-S"))
			strcat(reconMethodName, "3D Ordered Subset Expectation Maximization with Point-Spread Function modelling ");
		if (strstr(d.reconstructionMethod, "VPFX"))
			strcat(reconMethodName, "VUE Point HD using Time Of Flight ");
		else if (strstr(d.reconstructionMethod, "VPFXS"))
			strcat(reconMethodName, "VUE Point HD using Time Of Flight with Point-Spread Function modelling ");
		if (strstr(d.reconstructionMethod, "Q.Clear"))
			strcat(reconMethodName, "VUE Point HD with regularization (smoothing) ");
		if (strstr(d.reconstructionMethod, "BLOB"))
			strcat(reconMethodName, "3D spherically symmetric basis function ");
		if (strstr(d.reconstructionMethod, "FilteredBack") || strstr(d.reconstructionMethod, "Filtered Back") || strstr(d.reconstructionMethod, "Filtered Backprojection"))
			strcat(reconMethodName, "Filtered Back Projection ");
		if (strstr(d.reconstructionMethod, "3DRP"))
			strcat(reconMethodName, "3D Kinahan-Rogers ");
		// remove trailing spaces
		if ((strlen(reconMethodName) > 0) && (reconMethodName[strlen(reconMethodName) - 1] == ' '))
			reconMethodName[strlen(reconMethodName) - 1] = '\0';
	}
	json_Str(fp, "\t\"ReconMethodName\": \"%s\",\n", reconMethodName);
	int iterations = 0;
	// note, some vendors write 'OSEM3D-OP-PSFi10s16' others 'OP-OSEM4i21s'
	//  order matters `OP-OSEM4i21s` should have i=4 NOT i=21
	bool sEnd = strlen(d.reconstructionMethod) == 0 ? false : (d.reconstructionMethod[strlen(d.reconstructionMethod) - 1] == 's');
	for (int i = 1; i < 33; i++) {
		char stri[12];
		if (sEnd)
			snprintf(stri, 12, "%di", i);
		else
			snprintf(stri, 12, "i%d", i);
		if (strstr(d.reconstructionMethod, stri))
			iterations = i;
	}
	int subsets = 0;
	for (int i = 1; i < 32; i++) {
		char stri[12];
		if (sEnd)
			snprintf(stri, 12, "%ds", i);
		else
			snprintf(stri, 12, "s%d", i);
		if (strstr(d.reconstructionMethod, stri))
			subsets = i;
	}
	if ((subsets > 0) && (iterations > 0)) {
		fprintf(fp, "\t\"ReconMethodParameterLabels\": [\"subsets\", \"iterations\"],\n");
		fprintf(fp, "\t\"ReconMethodParameterValues\": [\n");
		fprintf(fp, "\t\t%d,\n", subsets);
		fprintf(fp, "\t\t%d\t],\n", iterations);
	}
	// printf("::::%s ->'%s' : s%d i%d\n", d.reconstructionMethod, reconMethodName, subsets, iterations);
	// END issue 802
	// BIDS-PET schema types ScatterFraction strictly as `array` (unlike
	// ReconFilterSize which is number-or-array), so a scalar is a validator
	// type error — emit a single-element array. Sibling DecayCorrectionFactor /
	// FrameDuration are likewise arrays.
	json_Float(fp, "\t\"ScatterFraction\": [%g],\n", d.scatterFraction);
	if (dti4D->decayFactor[0] >= 0.0) { // see BEP009 PET https://docs.google.com/document/d/1mqMLnxVdLwZjDd4ZiWFqjEAmOmfcModA_R535v3eQs0
		fprintf(fp, "\t\"DecayCorrectionFactor\": [\n");
		for (int i = 0; i < h->dim[4]; i++) {
			if (i != 0)
				fprintf(fp, ",\n");
			if (dti4D->decayFactor[i] < 0)
				break;
			fprintf(fp, "\t\t%g", dti4D->decayFactor[i]);
		}
		fprintf(fp, "\t],\n");
	} else if (d.decayFactor > 0) { // single volume
		fprintf(fp, "\t\"DecayFactor\": [\n\t\t%g\t],\n", d.decayFactor);
	}
	if ((h->dim[4] > 1) && (dti4D->volumeOnsetTime[0] >= 0.0)) { // see BEP009 PET https://docs.google.com/document/d/1mqMLnxVdLwZjDd4ZiWFqjEAmOmfcModA_R535v3eQs0
		fprintf(fp, "\t\"FrameTimesStart\": [\n");
		for (int i = 0; i < h->dim[4]; i++) {
			if (i != 0)
				fprintf(fp, ",\n");
			if (dti4D->volumeOnsetTime[i] < 0)
				break;
			fprintf(fp, "\t\t%g", dti4D->volumeOnsetTime[i]);
		}
		fprintf(fp, "\t],\n");
	} else if ((d.decayFactor > 0) && (h->dim[4] == 1)) {
		double seriesSec = -1.0;
		if ((d.modality == kMODALITY_PT) && (d.seriesTime > 0.0))
			seriesSec = dicomTimeToSec(d.seriesTime);
		double tStart = 0.0;
		if (seriesSec >= 0) {
			double acqSec = dicomTimeToSec(d.acquisitionTime);
			tStart = (acqSec >= 0) ? (acqSec - seriesSec) : -1.0;
			if (tStart < 0)
				tStart = 0;
		}
		fprintf(fp, "\t\"FrameTimesStart\": [\n\t\t%g\t],\n", tStart);
	}

	if ((h->dim[4] > 0) && (dti4D->frameDuration[0] >= 0.0)) { // see BEP009 PET https://docs.google.com/document/d/1mqMLnxVdLwZjDd4ZiWFqjEAmOmfcModA_R535v3eQs0
		fprintf(fp, "\t\"FrameDuration\": [\n");
		for (int i = 0; i < h->dim[4]; i++) {
			if (i != 0)
				fprintf(fp, ",\n");
			if (dti4D->frameDuration[i] < 0)
				break;
			if ((isSameFloatGE(dti4D->frameDuration[i], 0.0)) && (d.TR > 0.0))
				fprintf(fp, "\t\t%g", d.TR / 1000.0); // from 0018,1242 ms -> sec
			else
				fprintf(fp, "\t\t%g", dti4D->frameDuration[i] / 1000.0); // from 0018,1242 ms -> sec
		}
		fprintf(fp, "\t],\n");
	}
	if ((dti4D->frameReferenceTime[0] >= 0.0) && (h->dim[4] > 1)) { // see BEP009 PET https://docs.google.com/document/d/1mqMLnxVdLwZjDd4ZiWFqjEAmOmfcModA_R535v3eQs0
		bool varies = false;
		for (int i = 0; i < h->dim[4]; i++)
			if (dti4D->frameReferenceTime[i] != dti4D->frameReferenceTime[0])
				varies = true;
		if (varies) {
			fprintf(fp, "\t\"FrameReferenceTime\": [\n");
			for (int i = 0; i < h->dim[4]; i++) {
				if (i != 0)
					fprintf(fp, ",\n");
				if (dti4D->frameReferenceTime[i] < 0)
					break;
				fprintf(fp, "\t\t%g", dti4D->frameReferenceTime[i] / 1000.0); // from 0018,1242 ms -> sec
			}
			fprintf(fp, "\t],\n");
		}
	}
	// issue 983: Siemens ConvolutionKernel is "<Type><Size>", e.g. "XYZ Gauss4.00" -> "XYZ Gauss" + 4.0
	// Only the first value of a multi-valued kernel is parsed: Siemens CT "Bv40d\3" is not "Bv40d\" + 3
	if (isnan(d.reconFilterSize) && (strlen(d.convolutionKernel) > 0)) {
		int kernelLen = (int)strcspn(d.convolutionKernel, "\\");
		int splitAt = -1;
		for (int i = 0; i < kernelLen; i++) {
			char c = d.convolutionKernel[i];
			if ((c >= '0' && c <= '9') || c == '.') {
				if (splitAt < 0)
					splitAt = i;
			} else if (c != ' ') {
				splitAt = -1; // letters after digits: not "<name><number>"; reset
			}
		}
		if (splitAt > 0) {
			char kernelName[kDICOMStr] = "";
			strncpy(kernelName, d.convolutionKernel, splitAt);
			kernelName[splitAt] = '\0';
			for (int i = (int)strlen(kernelName) - 1; i >= 0 && kernelName[i] == ' '; i--)
				kernelName[i] = '\0';
			double kernelSize = atof(&d.convolutionKernel[splitAt]);
			json_Str(fp, "\t\"ReconFilterType\": \"%s\",\n", kernelName);
			if (kernelSize > 0.0)
				fprintf(fp, "\t\"ReconFilterSize\": %g,\n", kernelSize);
		}
	} else {
		json_FloatNotNan(fp, "\t\"ReconFilterSize\": %g,\n", d.reconFilterSize);
	}
	if ((d.modality == kMODALITY_PT) && ((d.seriesTime > 0.0) || (d.acquisitionTime > 0.0))) {
		// issue 983: SeriesTime must be included
		if (d.seriesTime > 0.0) {
			int time = (int)d.seriesTime;
			int hours = time / 10000;
			int minutes = (time / 100) % 100;
			int seconds = time % 100;
			fprintf(fp, "\t\"SeriesTime\": \"%02d:%02d:%02d\",\n", hours, minutes, seconds);
		}
		// PET AcquisitionTime: emit the raw DICOM (0008,0032) alongside SeriesTime.
		// The two can differ (dynamic / multi-bed / time-subset recons); PET2BIDS
		// consumes both raw anchors to choose the time-zero convention. This is the
		// raw tag (seconds %09.6f, ISO/BIDS ACQTIME_FMT), NOT the deprecated
		// TimeZero=AcquisitionTime derivation the block comment below rejects. The
		// general emitter (~L2286) skips PET, so this is the sole PET AcquisitionTime.
		if (d.acquisitionTime > 0.0) {
			int ahours = (int)(d.acquisitionTime / 10000);
			int amins = ((int)(d.acquisitionTime / 100)) % 100;
			double asecs = d.acquisitionTime - (ahours * 10000 + amins * 100);
			fprintf(fp, "\t\"AcquisitionTime\": \"%02d:%02d:%09.6f\",\n", ahours, amins, asecs);
		}
		double t = (d.seriesTime > 0.0) ? d.seriesTime : d.acquisitionTime;
		// DELIBERATELY do NOT emit TimeZero or InjectionStart (issue #983 / PR
		// #1014). dcm2niix emits the raw SeriesTime (above) and lets a PET-BIDS
		// finalizer (e.g. PET2BIDS) choose the time-zero convention:
		//  - the old TimeZero used AcquisitionTime, which is wrong for dynamic /
		//    multi-bed / time-subset reconstructions (AcquisitionTime != scan
		//    start; decay correction + FrameTimesStart are relative to SeriesTime).
		//  - InjectionStart can't be derived: Siemens RadiopharmaceuticalStartTime
		//    is the dose-MEASUREMENT time, not the injection time, so any emitted
		//    value (including 0) would be a fabrication. (The ADMIN branch below
		//    still uses that field for ImageDecayCorrectionTime — a different,
		//    DICOM-defined semantic: the decay-correction REFERENCE time, not an
		//    injection assertion — so that use is defensible, not contradictory.)
		// These fields ARE BIDS-PET required, so raw dcm2niix output is
		// intentionally not validator-complete for PET — that is by design;
		// PET2BIDS adds TimeZero/InjectionStart downstream. DO NOT re-enable.
		// (`t` remains used by the ADMIN decay-correction branch below.)
		fprintf(fp, "\t\"ScanStart\": 0,\n");
		if (strlen(d.decayCorrection) > 0) {
			bool corrected = (strcmp(d.decayCorrection, "NONE") != 0);
			fprintf(fp, "\t\"ImageDecayCorrected\": %s,\n", corrected ? "true" : "false");
			if (corrected && (strcmp(d.decayCorrection, "START") == 0))
				fprintf(fp, "\t\"ImageDecayCorrectionTime\": 0,\n");
			else if (corrected && (strcmp(d.decayCorrection, "ADMIN") == 0) && (d.radiopharmaceuticalStartTime > 0.0)) {
				// ADMIN = DICOM (0054,1102) "decay-corrected to the radiopharmaceutical
				// ADMINistration time": the decay-correction REFERENCE, NOT an injection
				// assertion (see block comment above). Reported relative to the
				// raw series-time anchor `t` (SeriesTime, else AcquisitionTime) — NOT
				// a TimeZero field, which dcm2niix deliberately does not emit (issue
				// #983 / PR #1014); PET2BIDS picks the time-zero convention downstream.
				double injSec = dicomTimeToSec(d.radiopharmaceuticalStartTime);
				double t0Sec = dicomTimeToSec(t);
				if ((injSec >= 0) && (t0Sec >= 0))
					fprintf(fp, "\t\"ImageDecayCorrectionTime\": %g,\n", injSec - t0Sec);
			}
		}
	}
	// CT parameters
	json_Float(fp, "\t\"ExposureTime\": %g,\n", d.exposureTimeMs / 1000.0);
	json_Float(fp, "\t\"XRayTubeCurrent\": %g,\n", d.xRayTubeCurrent);
	if ((d.TE > 0.0) && (d.isXRay))
		fprintf(fp, "\t\"XRayExposure\": %g,\n", d.TE);
	// MRI parameters
	if (!d.isXRay) { // with CT scans, slice thickness often varies
		// beware, not used correctly by all vendors https://public.kitware.com/pipermail/insight-users/2005-September/014711.html
		json_Float(fp, "\t\"SliceThickness\": %g,\n", d.zThick);
		json_Float(fp, "\t\"SpacingBetweenSlices\": %g,\n", d.zSpacing);
	}
	// Unequal slice spacing: each NIfTI slice's distance (mm, along the bed) from
	// slice 0. The raw image's affine places slice 0 exactly; these place every slice.
	if (nSlicePositions > 1) {
		fprintf(fp, "\t\"SlicePositions\": [\n");
		for (int k = 0; k < nSlicePositions; k++)
			fprintf(fp, "\t\t%g%s\n", slicePositions[k], (k < nSlicePositions - 1) ? "," : "");
		fprintf(fp, "\t],\n");
	}
	// if (!opts.isAnonymizeBIDS) //issue668 is SAR identifiable??
	// an identical sequence can create different SAR and TablePosition depending on participant
	json_Float(fp, "\t\"SAR\": %g,\n", d.SAR);
	if (d.CSA.tablePos[0] > 0.0)
		fprintf(fp, "\t\"TablePosition\": [\n\t\t%g,\n\t\t%g,\n\t\t%g\t],\n", d.CSA.tablePos[1] + 0.0f, d.CSA.tablePos[2] + 0.0f, d.CSA.tablePos[3] + 0.0f); // +0 turns -0 into 0

	if (d.numberOfAverages > 1.0)
		json_Float(fp, "\t\"NumberOfAverages\": %g,\n", d.numberOfAverages);
	if ((d.echoNum > 1) || ((d.isMultiEcho) && (d.echoNum > 0)))
		fprintf(fp, "\t\"EchoNumber\": %d,\n", d.echoNum);
	if ((d.TE > 0.0) && (!d.isXRay)) {
		if ((d.manufacturer == kMANUFACTURER_GE) && (d.isRealIsPhaseMapHz) && (d.velocityEncodeScaleGE < 0)) { // issue617, only set for GE fieldmaphz
			json_Float(fp, "\t\"EchoTime1\": %g,\n", d.TE / 1000.0);
			json_Float(fp, "\t\"EchoTime2\": %g,\n", d.TE / 1000.0 - 1.0 / (2.0 * M_PI * d.velocityEncodeScaleGE));
			// delta TE = -1/(2 * pi * velocityEncodeScaleGE)
		} else
			fprintf(fp, "\t\"EchoTime\": %g,\n", d.TE / 1000.0);
	}
	// if ((d.TE2 > 0.0) && (!d.isXRay)) fprintf(fp, "\t\"EchoTime2\": %g,\n", d.TE2 / 1000.0 );
	if (dti4D->frameDuration[0] < 0.0) // e.g. PET scans can have variable TR
		json_Float(fp, "\t\"RepetitionTime\": %g,\n", d.TR / 1000.0);
	json_Float(fp, "\t\"RepetitionTimeExcitation\": %g,\n", dti4D->repetitionTimeExcitation);
	json_Float(fp, "\t\"RepetitionTimeInversion\": %g,\n", dti4D->repetitionTimeInversion);
	json_Bool(fp, "\t\"MTState\": %s,\n", d.mtState); // BIDS suggests 0018,9020 but Siemens V-series do not populate this, alternatives are CSA or (0018,0021) CS [SK\MTC\SP]
	// SpoilingState
	bool isSpoiled = (d.spoiling > kSPOILING_NONE);
	if (d.spoiling == kSPOILING_NONE)
		json_Bool(fp, "\t\"SpoilingState\": %s,\n", false);
	// BIDS suggests 0018,9016 but Siemens V-series do not populate this, fall back to (0018,0021) CS [SK\MTC\SP]. Match SP at every legal token position (leading, sole, or delimited) so isSP and SpoilingState stay in sync with the PulseSequenceType heuristic
	if ((d.spoiling == kSPOILING_UNKNOWN) &&
		((strncmp(d.sequenceVariant, "SP\\", 3) == 0) ||
		 (strcmp(d.sequenceVariant, "SP") == 0) ||
		 (strstr(d.sequenceVariant, "\\SP") != NULL)))
		isSpoiled = true;
	if (isSpoiled)
		json_Bool(fp, "\t\"SpoilingState\": %s,\n", true);
	if (d.spoiling == kSPOILING_RF)
		fprintf(fp, "\t\"SpoilingType\": \"RF\",\n");
	if (d.spoiling == kSPOILING_GRADIENT)
		fprintf(fp, "\t\"SpoilingType\": \"GRADIENT\",\n");
	if (d.spoiling == kSPOILING_RF_AND_GRADIENT)
		fprintf(fp, "\t\"SpoilingType\": \"COMBINED\",\n");
	json_Float(fp, "\t\"InversionTime\": %g,\n", d.TI / 1000.0);
	json_Float(fp, "\t\"FlipAngle\": %g,\n", d.flipAngle);
	if (d.isVariableFlipAngle)
		json_Bool(fp, "\t\"VariableFlipAngleFlag\": %s,\n", true); // BIDS suggests 0018,9020 but Siemens V-series do not populate this, alternatives are CSA or (0018,0021) CS [SK\MTC\SP]
	bool interp = false;										   // 2D interpolation
	float phaseOversampling = 0.0;
	// n.b. https://neurostars.org/t/getting-missing-ge-information-required-by-bids-for-common-preprocessing/1357/7
	if (d.manufacturer == kMANUFACTURER_UIH)
		json_Str(fp, "\t\"PhaseEncodingDirectionDisplayed\": \"%s\",\n", d.phaseEncodingDirectionDisplayedUIH);
	if ((d.manufacturer == kMANUFACTURER_GE) && (d.phaseEncodingGE != kGE_PHASE_ENCODING_POLARITY_UNKNOWN)) { // only set for GE
		if (d.phaseEncodingGE == kGE_PHASE_ENCODING_POLARITY_UNFLIPPED)
			fprintf(fp, "\t\"PhaseEncodingPolarityGE\": \"Unflipped\",\n");
		if (d.phaseEncodingGE == kGE_PHASE_ENCODING_POLARITY_FLIPPED)
			fprintf(fp, "\t\"PhaseEncodingPolarityGE\": \"Flipped\",\n");
	}
	// GE specific fields
	if (d.shimGradientX > -33333)
		fprintf(fp, "\t\"ShimSetting\": [\n\t\t%d,\n\t\t%d,\n\t\t%d\t],\n", d.shimGradientX, d.shimGradientY, d.shimGradientZ);
	json_Str(fp, "\t\"PrescanReuseString\": \"%s\",\n", d.prescanReuseString);
	float delayTimeInTR = -0.01;
	float repetitionTimePreparation = 0.0;
	// GE Diffusion specific fields
	if ((d.epiVersionGE == kGE_EPI_EPI2) || (d.internalepiVersionGE == 2)) {
		if (d.numberOfDiffusionDirectionGE > 0)
			fprintf(fp, "\t\"NumberOfDiffusionDirectionGE\": %d,\n", d.numberOfDiffusionDirectionGE);
		if (d.numberOfDiffusionT2GE > 0)
			fprintf(fp, "\t\"NumberOfDiffusionT2GE\": %d,\n", d.numberOfDiffusionT2GE);
		if (d.tensorFileGE > 0)
			fprintf(fp, "\t\"TensorFileNumberGE\": %d,\n", d.tensorFileGE);
		if (opts.diffCyclingModeGE >= 0) {
			fprintf(fp, "\t\"DiffGradientCyclingGE\": \"OVERRIDE\",\n"); // see issue 635
			d.diffCyclingModeGE = opts.diffCyclingModeGE;
		}
		if (d.diffCyclingModeGE > 0) {
			if (d.diffCyclingModeGE == kGE_DIFF_CYCLING_OFF)
				fprintf(fp, "\t\"DiffGradientCyclingGE\": \"OFF\",\n");
			if (d.diffCyclingModeGE == kGE_DIFF_CYCLING_ALLTR)
				fprintf(fp, "\t\"DiffGradientCyclingGE\": \"ALLTR\",\n");
			if (d.diffCyclingModeGE == kGE_DIFF_CYCLING_2TR)
				fprintf(fp, "\t\"DiffGradientCyclingGE\": \"2TR\",\n");
			if (d.diffCyclingModeGE == kGE_DIFF_CYCLING_3TR)
				fprintf(fp, "\t\"DiffGradientCyclingGE\": \"3TR\",\n");
			// codespell:disable
			if (d.diffCyclingModeGE == kGE_DIFF_CYCLING_SPOFF)
				fprintf(fp, "\t\"DiffGradientCyclingGE\": \"SPOFF\",\n");
			// codespell:enable
		}
	}
#ifdef myReadAsciiCsa
	if ((d.manufacturer == kMANUFACTURER_SIEMENS) && (d.CSA.SeriesHeader_offset > 0) && (d.CSA.SeriesHeader_length > 0)) {
		float pf = 1.0f; // partial fourier
		float shimSetting[8];
		char protocolName[kDICOMStrLarge], fmriExternalInfo[kDICOMStrLarge], coilID[kDICOMStrLarge], consistencyInfo[kDICOMStrLarge], coilElements[kDICOMStrLarge], pulseSequenceDetails[kDICOMStrLarge], wipMemBlock[kDICOMStrExtraLarge];
		// E11's gradient flag enables increased spoiling. A lone RF flag leaves the type unknown.
		bool checkSpoiling = (d.spoiling == kSPOILING_UNKNOWN) && isSpoiled &&
							 (strcmp(d.softwareVersions, "syngo MR E11") == 0) && (strstr(d.scanningSequence, "GR") != NULL);
		bool combinedSpoiling = false;
		TCsaAscii csaAscii;
		siemensCsaAscii(filename, &csaAscii, d.CSA.SeriesHeader_offset, d.CSA.SeriesHeader_length, shimSetting, coilID, consistencyInfo, coilElements, pulseSequenceDetails, fmriExternalInfo, protocolName, wipMemBlock, checkSpoiling ? &combinedSpoiling : NULL);
		if (combinedSpoiling)
			fprintf(fp, "\t\"SpoilingType\": \"COMBINED\",\n");
		if ((d.phaseEncodingLines < 1) && (csaAscii.phaseEncodingLines > 0))
			d.phaseEncodingLines = csaAscii.phaseEncodingLines;
		// issue 1024: Siemens 3D-EPI multi-echo shots = CSA sSliceArray.lConc concatenations.
		// Each shot is a separate pass through the slab, so RepetitionTime = single-pass VolTR
		// x MultiEchoShots. Emit from the in-scope csaAscii parsed just above (this is the
		// series representative that setBidsSiemens also parsed, so it equals
		// d.numberOfConcatenations; reading the local avoids depending on that transfer having
		// run). Emitted only for 3D EPI (bandwidthPerPixelPhaseEncode > 0) when > 1, so it is
		// not confused with generic 2D slice-group concatenations.
		if ((d.is3DAcq) && (d.bandwidthPerPixelPhaseEncode > 0.0) && (csaAscii.lConc > 1))
			fprintf(fp, "\t\"MultiEchoShots\": %d,\n", csaAscii.lConc);
		// MP2RAGE (lInvContrasts==2): (0018,0080) is the inversion-to-inversion time,
		// reported as BIDS RepetitionTimePreparation in seconds (PR #1031). NumberShots
		// (turbo factor) is emitted on XA only: sFastImaging.lTurboFactor is a stuck
		// constant on VB/VE; TR_GRE (RepetitionTimeExcitation) is not exported to DICOM
		// on any platform (echo spacing lives only in the raw twix/protocol).
		if ((csaAscii.lInvContrasts == 2) && (d.modality == kMODALITY_MR) && (d.TR > 0.0))
			repetitionTimePreparation = d.TR / 1000.0;
		// 215 on a VA60A MP2RAGE matches the protocol printout.
		if ((csaAscii.lInvContrasts == 2) && (d.isXA) && (csaAscii.turboFactor > 0))
			fprintf(fp, "\t\"NumberShots\": %d,\n", csaAscii.turboFactor);
		// if (d.phaseEncodingLines != csaAscii.phaseEncodingLines) //e.g. phaseOversampling
		//	printWarning("PhaseEncodingLines reported in DICOM (%d) header does not match value CSA-ASCII (%d) %s\n", d.phaseEncodingLines, csaAscii.phaseEncodingLines, pathoutname);
		delayTimeInTR = csaAscii.delayTimeInTR;
		if ((d.isHasPhase) && (csaAscii.TE0 > 0.0) && (csaAscii.TE1 > 0.0)) { // issue400
			// https://bids-specification.readthedocs.io/en/stable/04-modality-specific-files/01-magnetic-resonance-imaging-data.html
			json_Float(fp, "\t\"EchoTime1\": %g,\n", csaAscii.TE0 / 1000000.0);
			json_Float(fp, "\t\"EchoTime2\": %g,\n", csaAscii.TE1 / 1000000.0);
		}
		if (csaAscii.dAveragesDouble > 1.0) //*spcR_44ns fractional and independent of (0018,0083) DS NumberOfAverages, e.g. 0018,0083=2, dAveragesDouble = 1.4?
			json_Float(fp, "\t\"AveragesDouble\": %g,\n", csaAscii.dAveragesDouble);
		phaseOversampling = csaAscii.phaseOversampling;
		if ((d.CSA.mosaicSlices > 1) && (csaAscii.existUcImageNumb > 0)) {
			if (d.CSA.protocolSliceNumber1 < 2) {
				printWarning("Assuming mosaics saved in reverse order due to 'sSliceArray.ucImageNumb'\n");
				// never seen such an image in the wild.... sliceDir may need to be reversed
			}
			d.CSA.protocolSliceNumber1 = 2;
		}
		// ultra-verbose output for deciphering adFree/alFree/alTI values:
		/*
		if (opts.isVerbose > 1) {
			for (int i = 0; i < kMaxWipFree; i++)
				print_FloatNotNan("adFree[%d]=\t%g\n",i, csaAscii.adFree[i]);
			for (int i = 0; i < kMaxWipFree; i++)
				print_FloatNotNan("alFree[%d]=\t%g\n",i, csaAscii.alFree[i]);
			for (int i = 0; i < kMaxWipFree; i++)
				print_FloatNotNan("alTI[%d]=\t%g\n",i, csaAscii.alTI[i]);
		} //verbose
		*/
		bool isPCASL = false;
		bool isPASL = false;
		int nPLD = 0;
		// ASL specific tags - 2D pCASL Danny J.J. Wang http://www.loft-lab.org
		// ASL specific tags - 2D PASL Siemens Product XA30, n.b pasl/casl/pcasl set using 0018,9250
		if (strstr(pulseSequenceDetails, "ep2d_asl")) {
			json_FloatNotNan(fp, "\t\"LabelingDuration\": %g,\n", csaAscii.ulLabelingDuration * (1.0 / 1000000.0));	 // usec->sec
			json_FloatNotNan(fp, "\t\"PostLabelingDelay\": %g,\n", csaAscii.sPostLabelingDelay * (1.0 / 1000000.0)); // usec -> sec
		}
		// DZNE 3D-EPI: alFree[22] read polarity; Siemens omits zero-valued keys, so absent = Regular RO
		if (strstr(pulseSequenceDetails, "dzne_ep3d")) {
			const char *readPolarity[] = {"Regular RO", "Inverted RO", "Dual Polarity", "DP Calibration"};
			int rp = (int)csaAscii.alFree[22];
			if ((rp >= 0) && (rp <= 3))
				fprintf(fp, "\t\"ReadPolarity\": \"%s\",\n", readPolarity[rp]);
		}
		// ASL specific tags - 2D pCASL Danny J.J. Wang http://www.loft-lab.org
		if ((strstr(pulseSequenceDetails, "ep2d_pcasl")) || (strstr(pulseSequenceDetails, "ep2d_pcasl_UI_PHC"))) {
			isPCASL = true;
			repetitionTimePreparation = d.TR;
			json_FloatNotNan(fp, "\t\"LabelingDistance\": %g,\n", csaAscii.adFree[1]);						// mm, renamed for BIDS https://bids-specification.readthedocs.io/en/stable/glossary.html#labelingdistance-metadata
			json_FloatNotNan(fp, "\t\"PostLabelingDelay\": %g,\n", csaAscii.adFree[2] * (1.0 / 1000000.0)); // usec -> sec
			float num_RF_Block = csaAscii.adFree[3];
			json_FloatNotNan(fp, "\t\"NumRFBlocks\": %g,\n", num_RF_Block);
			// LabelingDuration = NumRFBlocks * 18.4 ms, where 18.4 ms = 0.92 (RF duty
			// cycle) * 20 ms (nominal RF block). Per Danny JJ Wang (email 2023-09-05);
			// the per-block timing is also documented in Korean J Radiol 2018;19(4)
			// (doi:10.3348/kjr.2018.0651). The constant is empirical/sequence-specific
			// — validate before reusing for non-LOFT pCASL implementations.
			json_FloatNotNan(fp, "\t\"LabelingDuration\": %g,\n", (0.92 * 20.0 * num_RF_Block) / 1000.0); // in seconds
			json_FloatNotNan(fp, "\t\"RFGap\": %g,\n", csaAscii.adFree[4] * (1.0 / 1000000.0));			  // usec -> sec
			json_FloatNotNan(fp, "\t\"MeanGzx10\": %g,\n", csaAscii.adFree[10]);
			json_FloatNotNan(fp, "\t\"PhiAdjust\": %g,\n", csaAscii.adFree[11]); // percent
		}
		// ASL specific tags - 3D pCASL Danny J.J. Wang http://www.loft-lab.org
		// The multi-delay LOFT variant "tgse_pcasl_loft" is handled separately below;
		// exclude it here so its keys are not emitted twice.
		if ((strstr(pulseSequenceDetails, "tgse_pcasl")) && (!strstr(pulseSequenceDetails, "tgse_pcasl_loft"))) {
			isPCASL = true;
			repetitionTimePreparation = d.TR;
			json_FloatNotNan(fp, "\t\"LabelingDuration\": %g,\n", csaAscii.adFree[2] * (1.0 / 1000000.0)); // usec -> sec
			json_FloatNotNan(fp, "\t\"RFGap\": %g,\n", csaAscii.adFree[4] * (1.0 / 1000000.0));			   // usec -> sec
			json_FloatNotNan(fp, "\t\"MeanGzx10\": %g,\n", csaAscii.adFree[10]);						   // mT/m
			json_FloatNotNan(fp, "\t\"T1\": %g,\n", csaAscii.adFree[12] * (1.0 / 1000000.0));			   // usec -> sec
			float num_RF_Block = csaAscii.adFree[3];
			json_FloatNotNan(fp, "\t\"NumRFBlocks\": %g,\n", num_RF_Block);
			// Unlike 2D ep2d_pcasl (which derives LabelingDuration from
			// NumRFBlocks * 18.4 ms), this 3D tgse_pcasl reports an explicit labeling
			// duration in adFree[2] (emitted above). Do NOT also emit the
			// NumRFBlocks-derived value: the two disagree (e.g. 1.2 s vs 1.5088 s) and
			// emitting both produced a duplicate "LabelingDuration" key. adFree[2] is
			// authoritative for this sequence.
		}
		// ASL specific tags - 3D multi-delay pCASL, LOFT (Danny J.J. Wang) tgse_pcasl_loft.
		// Modern Siemens sequence-designer build: the (up to 5) post-labeling delays are
		// in alFree[1..5] (usec) and their per-PLD control/label repeat counts in
		// alFree[8..12]; adFree[2] is the explicit labeling duration. Acquisition order is
		// M0 scan(s) first, then for each PLD alFree[8+i] label/control pairs (label first).
		// BIDS PostLabelingDelay lists the PLD of every volume in acquisition order, with 0
		// for each m0scan; reproinx.py derives _aslcontext.tsv from this array.
		if (strstr(pulseSequenceDetails, "tgse_pcasl_loft")) {
			isPCASL = true;
			repetitionTimePreparation = d.TR;
			json_FloatNotNan(fp, "\t\"LabelingDuration\": %g,\n", csaAscii.adFree[2] * (1.0 / 1000000.0)); // usec -> sec
			json_FloatNotNan(fp, "\t\"LabelingDistance\": %g,\n", csaAscii.adFree[1]);					 // mm
			json_FloatNotNan(fp, "\t\"NumRFBlocks\": %g,\n", csaAscii.adFree[3]);
			json_FloatNotNan(fp, "\t\"RFGap\": %g,\n", csaAscii.adFree[4] * (1.0 / 1000000.0)); // usec -> sec
			json_FloatNotNan(fp, "\t\"MeanGzx10\": %g,\n", csaAscii.adFree[10]);				   // mT/m
			// Background suppression is intrinsic to this multi-delay design (two M0 scans,
			// one PD- and one T1-weighted). Emit true; if a future variant makes it optional,
			// parse sPrepPulses.ucBloodSuppression instead.
			fprintf(fp, "\t\"BackgroundSuppression\": true,\n");
			fprintf(fp, "\t\"M0Type\": \"Included\",\n");
			int nRep[5], nPairs = 0;
			for (int i = 0; i < 5; i++) {
				nRep[i] = (int)(csaAscii.alFree[i + 8] + 0.5);
				if (nRep[i] < 0)
					nRep[i] = 0;
				nPairs += nRep[i];
			}
			fprintf(fp, "\t\"TotalAcquiredPairs\": %d,\n", nPairs); // BIDS-required for ASL
			int nM0 = h->dim[4] - (2 * nPairs); // leading volumes that are not a control/label pair
			// nM0 < 0 means the reps mapping disagrees with the acquired volume count;
			// skip the per-volume array rather than emit one longer than the image
			// (nM0 >= 0 guarantees nM0 + 2*nPairs == h->dim[4] exactly).
			if (nM0 >= 0) {
			// The first leading volume is the M0; any additional leading volumes are
			// Siemens dummy scans (acquired for T1 steady state, normally discarded).
			// BIDS has no dummy volume_type, so they must be dropped from the series;
			// tell reproinx which 0-based volumes to remove.
			if (nM0 > 1) {
				fprintf(fp, "\t\"ReproinxDropVolumes\": [");
				for (int i = 1; i < nM0; i++)
					fprintf(fp, "%s%d", (i > 1) ? "," : "", i);
				fprintf(fp, "],\n");
			}
			fprintf(fp, "\t\"PostLabelingDelay\": [\n");
			bool firstPLD = true;
			for (int i = 0; i < nM0; i++) { // m0scan -> 0
				fprintf(fp, "%s\t\t0", firstPLD ? "" : ",\n");
				firstPLD = false;
			}
			for (int p = 0; p < 5; p++) {
				double pldSec = csaAscii.alFree[p + 1] / 1000000.0; // usec -> sec
				for (int r = 0; r < (nRep[p] * 2); r++) {			// each rep = one label + one control volume
					fprintf(fp, "%s\t\t%g", firstPLD ? "" : ",\n", pldSec);
					firstPLD = false;
				}
			}
			fprintf(fp, "\t],\n");
			} // nM0 >= 0
		}
		// ASL specific tags - 2D PASL Siemens Product
		if (strstr(pulseSequenceDetails, "ep2d_pasl")) {
			isPASL = true;
			fprintf(fp, "\t\"PASLType\": \"PICORE\",\n");
			json_FloatNotNan(fp, "\t\"BolusDuration\": %g,\n", csaAscii.alTI[0] * (1.0 / 1000000.0)); // usec->sec
			json_FloatNotNan(fp, "\t\"InversionTime\": %g,\n", csaAscii.alTI[2] * (1.0 / 1000000.0)); // usec -> sec
		}
		// ASL specific tags - 3D PASL Siemens Product http://adni.loni.usc.edu/wp-content/uploads/2010/05/ADNI3_Basic_Siemens_Skyra_E11.pdf
		if (strstr(pulseSequenceDetails, "tgse_pasl")) {
			isPASL = true;
			fprintf(fp, "\t\"PASLType\": \"FAIR QII\",\n");
			json_FloatNotNan(fp, "\t\"BolusDuration\": %g,\n", csaAscii.alTI[0] * (1.0 / 1000000.0)); // usec->sec
			json_FloatNotNan(fp, "\t\"InversionTime\": %g,\n", csaAscii.alTI[2] * (1.0 / 1000000.0)); // usec -> sec
																									  // json_FloatNotNan(fp, "\t\"SaturationStopTime\": %g,\n", csaAscii.alTI[2] * (1.0/1000.0));
		}
		// PASL http://www.pubmed.com/11746944 http://www.pubmed.com/21606572
		if (strstr(pulseSequenceDetails, "ep2d_fairest")) {
			isPASL = true;
			fprintf(fp, "\t\"PASLType\": \"FAIR\",\n");
			json_FloatNotNan(fp, "\t\"PostInversionDelay\": %g,\n", csaAscii.adFree[2] * (1.0 / 1000.0)); // usec->sec
			json_FloatNotNan(fp, "\t\"PostLabelingDelay\": %g,\n", csaAscii.adFree[4] * (1.0 / 1000.0));  // usec -> sec
		}
		// ASL specific tags - Oxford (Thomas OKell)
		bool isOxfordASL = false;
		if (strstr(pulseSequenceDetails, "to_ep2d_VEPCASL")) { // Oxford 2D pCASL
			isOxfordASL = true;
			isPCASL = true;
			repetitionTimePreparation = d.TR;
			json_FloatNotNan(fp, "\t\"InversionTime\": %g,\n", csaAscii.alTI[2] * (1.0 / 1000000.0)); // ms->sec
			json_FloatNotNan(fp, "\t\"BolusDuration\": %g,\n", csaAscii.alTI[0] * (1.0 / 1000000.0)); // usec -> sec
			json_Float(fp, "\t\"LabelingPulseFlipAngle\": %g,\n", csaAscii.alFree[4]);				  // BIDS renaming TagRFFlipAngle -> LabelingPulseFlipAngle
			json_Float(fp, "\t\"LabelingPulseDuration\": %g,\n", csaAscii.alFree[5] / 1000000.0);	  // BIDS renaming TagRFDuration -> LabelingPulseDuration usec -> sec
			json_Float(fp, "\t\"TagRFSeparation\": %g,\n", csaAscii.alFree[6] / 1000000.0);			  // usec -> sec
			json_FloatNotNan(fp, "\t\"LabelingPulseAverageGradient\": %g,\n", csaAscii.adFree[0]);	  // BDS renaming MeanTagGradient -> LabelingPulseAverageGradient mTm
			json_FloatNotNan(fp, "\t\"LabelingPulseMaximumGradient\": %g,\n", csaAscii.adFree[1]);	  // BIDS renaming TagGradientAmplitude -> LabelingPulseMaximumGradient mTm
			json_Float(fp, "\t\"TagDuration\": %g,\n", csaAscii.alFree[9] / 1000.0);				  // ms -> sec
			json_Float(fp, "\t\"MaximumT1Opt\": %g,\n", csaAscii.alFree[10] / 1000.0);				  // ms -> sec
			// report post label delay
			bool isValid = true; // detect gaps in PLD array: If user sets PLD1=250, PLD2=0 PLD3=375 only PLD1 was acquired
			for (int k = 11; k < 31; k++) {
				if ((isnan(csaAscii.alFree[k])) || (csaAscii.alFree[k] <= 0.0))
					isValid = false;
				if (isValid)
					nPLD++;
			} // for k
			if (nPLD > 0) {									 // record PostLabelDelays, these are listed as "PLD0","PLD1",etc in PDF
				fprintf(fp, "\t\"PostLabelingDelay\": [\n"); // BIDS renaming InitialPostLabelDelay -> PostLabelingDelay https://docs.google.com/document/d/15tnn5F10KpgHypaQJNNGiNKsni9035GtDqJzWqkkP6c/edit#
				for (int i = 0; i < nPLD; i++) {
					if (i != 0)
						fprintf(fp, ",\n");
					fprintf(fp, "\t\t%g", csaAscii.alFree[i + 11] / 1000.0); // ms -> sec
				}
				fprintf(fp, "\t],\n");
			}
			/*isValid = true; //detect gaps in PLD array: If user sets PLD1=250, PLD2=0 PLD3=375 only PLD1 was acquired
			for (int k = 11; k < 31; k++) {
				if (isValid) {
					char newstr[256];
					snprintf(newstr, 256, "\t\"PLD%d\": %%g,\n", k-11);
					json_Float(fp, newstr, csaAscii.alFree[k]/ 1000.0); //ms -> sec
					if (csaAscii.alFree[k] <= 0.0) isValid = false;
				}//isValid
			} //for k */
			for (int k = 3; k < 11; k++) { // vessel locations
				char newstr[256];
				snprintf(newstr, 256, "\t\"sWipMemBlockAdFree%d\": %%g,\n", k); // issue483: sWipMemBlock.AdFree -> sWipMemBlockAdFree
				json_FloatNotNan(fp, newstr, csaAscii.adFree[k]);
			}
		}
		if (strstr(pulseSequenceDetails, "jw_tgse_VEPCASL")) { // Oxford 3D pCASL
			isPCASL = true;
			isOxfordASL = true;
			json_Float(fp, "\t\"TagRFFlipAngle\": %g,\n", csaAscii.alFree[6]);
			json_Float(fp, "\t\"TagRFDuration\": %g,\n", csaAscii.alFree[7] / 1000000.0);	// usec -> sec
			json_Float(fp, "\t\"TagRFSeparation\": %g,\n", csaAscii.alFree[8] / 1000000.0); // usec -> sec
			json_Float(fp, "\t\"MaximumT1Opt\": %g,\n", csaAscii.alFree[9] / 1000.0);		// ms -> sec
			json_Float(fp, "\t\"Tag0\": %g,\n", csaAscii.alFree[10] / 1000.0);				// DelayTimeInTR usec -> sec
			json_Float(fp, "\t\"Tag1\": %g,\n", csaAscii.alFree[11] / 1000.0);				// DelayTimeInTR usec -> sec
			json_Float(fp, "\t\"Tag2\": %g,\n", csaAscii.alFree[12] / 1000.0);				// DelayTimeInTR usec -> sec
			json_Float(fp, "\t\"Tag3\": %g,\n", csaAscii.alFree[13] / 1000.0);				// DelayTimeInTR usec -> sec
			bool isValid = true;															// detect gaps in PLD array: If user sets PLD1=250, PLD2=0 PLD3=375 only PLD1 was acquired
			for (int k = 30; k < 38; k++) {
				if ((isnan(csaAscii.alFree[k])) || (csaAscii.alFree[k] <= 0.0))
					isValid = false;
				if (isValid)
					nPLD++;
			} // for k
			if (nPLD > 0) {										 // record PostLabelDelays, these are listed as "PLD0","PLD1",etc in PDF
				fprintf(fp, "\t\"InitialPostLabelDelay\": [\n"); // https://docs.google.com/document/d/15tnn5F10KpgHypaQJNNGiNKsni9035GtDqJzWqkkP6c/edit#
				for (int i = 0; i < nPLD; i++) {
					if (i != 0)
						fprintf(fp, ",\n");
					fprintf(fp, "\t\t%g", csaAscii.alFree[i + 30] / 1000.0); // ms -> sec
				}
				fprintf(fp, "\t],\n");
			}
			/*
			json_Float(fp, "\t\"PLD0\": %g,\n", csaAscii.alFree[30]/1000.0);
			json_Float(fp, "\t\"PLD1\": %g,\n", csaAscii.alFree[31]/1000.0);
			json_Float(fp, "\t\"PLD2\": %g,\n", csaAscii.alFree[32]/1000.0);
			json_Float(fp, "\t\"PLD3\": %g,\n", csaAscii.alFree[33]/1000.0);
			json_Float(fp, "\t\"PLD4\": %g,\n", csaAscii.alFree[34]/1000.0);
			json_Float(fp, "\t\"PLD5\": %g,\n", csaAscii.alFree[35]/1000.0);
			*/
		}
		if (isOxfordASL) { // properties common to 2D and 3D ASL
			// labelling plane
			fprintf(fp, "\t\"TagPlaneDThickness\": %g,\n", csaAscii.dThickness);
			fprintf(fp, "\t\"TagPlaneUlShape\": %g,\n", csaAscii.ulShape);
			fprintf(fp, "\t\"TagPlaneSPositionDTra\": %g,\n", csaAscii.sPositionDTra);
			fprintf(fp, "\t\"TagPlaneSNormalDTra\": %g,\n", csaAscii.sNormalDTra);
		}
		if (isPCASL)
			fprintf(fp, "\t\"ArterialSpinLabelingType\": \"PCASL\",\n");
		if (isPASL)
			fprintf(fp, "\t\"ArterialSpinLabelingType\": \"PASL\",\n");
		// AcquisitionVoxelSize uses slice thickness (without gap)
		//  https://bids-specification.readthedocs.io/en/stable/04-modality-specific-files/01-magnetic-resonance-imaging-data.html#common-metadata-fields-applicable-to-both-pcasl-and-pasl
		if (((isPASL) || (isPCASL)) && (csaAscii.interp <= 0))
			fprintf(fp, "\t\"AcquisitionVoxelSize\": [\n\t\t%g,\n\t\t%g,\n\t\t%g\t],\n", d.xyzMM[1], d.xyzMM[2], d.zThick);
		int maxEchoNum = csaAscii.lContrasts; // this stores number of echoes, but maybe other contrasts (PLD)
		if (maxEchoNum < 1)
			maxEchoNum = 1;
		if (nPLD < 1)
			nPLD = 1;
		int nContrasts = nPLD * maxEchoNum;
		if (isPASL || isPCASL) {
			int totalAcquiredPairs = 0;
			if ((h->dim[4] % (nContrasts * 2)) == 0) {
				// n.b. M0Type requires information about other series
				// either "Separate" or "Absent"
				// fprintf(fp, "\t\"M0Type\": \"Separate\",\n");
			} else if (((h->dim[4] - 1) % (nContrasts * 2)) == 0) {
				fprintf(fp, "\t\"M0Type\": \"Included\",\n");
			} else {
				printWarning("Unable to determine M0Type\n");
			}
			if (totalAcquiredPairs > 0)
				fprintf(fp, "\t\"TotalAcquiredPairs\": %d,\n", totalAcquiredPairs);
		}
		// lund free waveform sequence, see https://github.com/filip-szczepankiewicz/fwf_sequence_tools
		if ((strstr(pulseSequenceDetails, "ep2d_diff_fwf") != 0) || (strstr(pulseSequenceDetails, "ep2d_diff_sms_fwf_simple") != 0)) {
			for (int i = 0; i < kMaxWipFree; i++) {
				if (!isnan(csaAscii.adFree[i]))
					fprintf(fp, "\t\"FWF_adFree[%i]\": %g,\n", i, csaAscii.adFree[i]);
			}

			for (int i = 0; i < kMaxWipFree; i++) {
				if (!isnan(csaAscii.alFree[i]))
					fprintf(fp, "\t\"FWF_alFree[%i]\": %g,\n", i, csaAscii.alFree[i]);
			}

			for (int d = 0; d < 3; d++) {
				char str[4096];
				strcpy(str, "");
				for (int i = 0; i < csaAscii.freeDiffusionN; i++) {
					char tmp[10];
					snprintf(tmp, 10, "%1.4f", csaAscii.freeDiffusionVec[i].v[d]);
					strcat(str, tmp);
					if ((i + 1) < csaAscii.freeDiffusionN)
						strcat(str, ", ");
				}
				char dchar = 'x' + d;
				fprintf(fp, "\t\"FWF_DVS%c\": [ %s ],\n", dchar, str);
			}
		}
		// general properties
		if ((csaAscii.partialFourier > 0) && ((d.modality == kMODALITY_MR))) { // check MR, e.g. do not report for Siemens PET
			// https://github.com/ismrmrd/siemens_to_ismrmrd/blob/master/parameter_maps/IsmrmrdParameterMap_Siemens_EPI_FLASHREF.xsl
			if (csaAscii.partialFourier == 1)
				pf = 0.5; // 4/8
			if (csaAscii.partialFourier == 2)
				pf = 0.625; // 5/8
			if (csaAscii.partialFourier == 4)
				pf = 0.75;
			if (csaAscii.partialFourier == 8)
				pf = 0.875;
			if (pf < 1.0) {
				fprintf(fp, "\t\"PartialFourier\": %g,\n", pf);
				// ucPhasePartialFourier is phase-only; BIDS recommends a direction whenever PartialFourier is set
				if (d.partialFourierDirection == kPARTIAL_FOURIER_DIRECTION_UNKNOWN)
					d.partialFourierDirection = kPARTIAL_FOURIER_DIRECTION_PHASE;
			}
		}
		if (csaAscii.interp > 0) { // in-plane interpolation
			interp = true;
			fprintf(fp, "\t\"Interpolation2D\": %d,\n", interp);
		}
		if (csaAscii.baseResolution > 0)
			fprintf(fp, "\t\"BaseResolution\": %d,\n", csaAscii.baseResolution);
		if (shimSetting[0] != 0.0) {
			fprintf(fp, "\t\"ShimSetting\": [\n");
			for (int i = 0; i < 8; i++) {
				if (i != 0)
					fprintf(fp, ",\n");
				fprintf(fp, "\t\t%g", shimSetting[i]);
			}
			fprintf(fp, "\t],\n");
		}
		if (d.CSA.numDti > 0) { //
			if (csaAscii.difBipolar == 1)
				fprintf(fp, "\t\"DiffusionScheme\": \"Bipolar\",\n");
			if (csaAscii.difBipolar == 2)
				fprintf(fp, "\t\"DiffusionScheme\": \"Monopolar\",\n");
		}
		// DelayTimeInTR
		//  https://groups.google.com/forum/#!topic/bids-discussion/nmg1BOVH1SU
		//  https://groups.google.com/forum/#!topic/bids-discussion/seD7AtJfaFE
		json_Float(fp, "\t\"DelayTime\": %g,\n", delayTimeInTR / 1000000.0); // DelayTimeInTR usec -> sec
		if (d.modality == kMODALITY_MR)
			json_Float(fp, "\t\"TxRefAmp\": %g,\n", csaAscii.txRefAmp);
		if (d.modality == kMODALITY_MR)
			json_Float(fp, "\t\"PhaseResolution\": %g,\n", csaAscii.phaseResolution);
		json_Float(fp, "\t\"PhaseOversampling\": %g,\n", phaseOversampling);
		json_Float(fp, "\t\"VendorReportedEchoSpacing\": %g,\n", csaAscii.echoSpacing / 1000000.0); // usec -> sec
		// ETD and epiFactor not useful/reliable https://github.com/rordenlab/dcm2niix/issues/127
		// if (echoTrainDuration > 0) fprintf(fp, "\t\"EchoTrainDuration\": %g,\n", echoTrainDuration / 1000000.0); //usec -> sec
		// if (epiFactor > 0) fprintf(fp, "\t\"EPIFactor\": %d,\n", epiFactor);
		// M4 audit follow-up: MRS sidecar parity with spec2nii. spec2nii's
		// RxCoil reads CSA ReceivingCoil (short coil-element identifier,
		// e.g. "HEA;HEP" on VB/VE sLASER) instead of the Phoenix Protocol
		// sCoilElementID.tCoilID long marketing label (e.g. "Head_32")
		// that the non-MRS image path emits as ReceiveCoilName. d.coilName
		// is overridden to the CSA value by readCSAforMRS on the MRS gate
		// (nii_dicom.cpp:~1858). For non-MRS Siemens, fall back to the
		// existing Phoenix Protocol coilID source so the standard image-
		// pipeline output is unchanged. XA-line MRS files where the CSA
		// and public tag agree (e.g. svs_se_135sws -> "HeadNeck_64") see
		// no observable difference either way.
		char *rxCoilSource = coilID;
		if (d.isMRS && d.coilName[0] != '\0')
			rxCoilSource = d.coilName;
		json_Str(fp, "\t\"ReceiveCoilName\": \"%s\",\n", rxCoilSource);
		if (d.modality == kMODALITY_MR)
			json_Str(fp, "\t\"ReceiveCoilActiveElements\": \"%s\",\n", coilElements);
		if (strcmp(coilElements, d.coilName) != 0)
			json_Str(fp, "\t\"CoilString\": \"%s\",\n", d.coilName);
		strcpy(d.coilName, "");
		json_Str(fp, "\t\"PulseSequenceDetails\": \"%s\",\n", pulseSequenceDetails);
		json_Str(fp, "\t\"FmriExternalInfo\": \"%s\",\n", fmriExternalInfo);
		char cmrrMeasurementUuid[kCMRRMeasurementUuidBufferLength];
		const char *outputUuid = NULL;
		if (cmrrUuidFromWipMemBlock(wipMemBlock, pulseSequenceDetails, cmrrMeasurementUuid)) {
			outputUuid = cmrrUuidForOutput(cmrrMeasurementUuid, opts.isAnonymizeBIDS, opts.isOmitPiiBIDS);
			if (opts.isAnonymizeBIDS)
				cmrrRedactLeadingUuid(wipMemBlock);
		}
		json_Str(fp, "\t\"WipMemBlock\": \"%s\",\n", wipMemBlock);
		if (outputUuid != NULL)
			fprintf(fp, "\t\"%s\": \"%s\",\n", kCMRRMeasurementUuidJsonKey, outputUuid);
		if (strlen(d.protocolName) < 1) // insert protocol name if it exists in CSA but not DICOM header: https://github.com/nipy/heudiconv/issues/80
			json_Str(fp, "\t\"ProtocolName\": \"%s\",\n", protocolName);
		if (csaAscii.refLinesPE > 0)
			fprintf(fp, "\t\"RefLinesPE\": %d,\n", csaAscii.refLinesPE);
		// https://github.com/bids-standard/bids-specification/pull/681#issuecomment-861767213
		if (csaAscii.combineMode == 1)
			fprintf(fp, "\t\"CoilCombinationMethod\": \"Sum of Squares\",\n");
		if (csaAscii.combineMode == 2)
			fprintf(fp, "\t\"CoilCombinationMethod\": \"Adaptive Combine\",\n");
		if ((csaAscii.ucMTC == 1) && (d.mtState < 0)) // precedence for 0018,9020 over CSA
			json_Bool(fp, "\t\"MTState\": %s,\n", 1);
		json_Str(fp, "\t\"ConsistencyInfo\": \"%s\",\n", consistencyInfo);
		if (csaAscii.accelFact3D > 0)
			d.accelFactOOP = csaAscii.accelFact3D;
		// see issue 672 if (csaAscii.accelFact3D > 1.01) json_Float(fp, "\t\"AccelFact3D\": %g,\n", csaAscii.accelFact3D); //see *spcR_44ns where "sPat.lAccelFactPE = 1", "sPat.lAccelFact3D = 2" (0051,1011) LO [p2], perhaps ParallelReductionFactorInPlane should be 1?
		if (csaAscii.parallelReductionFactorInPlane > 0) { // AccelFactorPE -> phase encoding
			// 1=SENSE, 2=GRAPPA, 32=SMS??, 256=CompressedSense?
			if (csaAscii.patMode == 1)
				fprintf(fp, "\t\"MatrixCoilMode\": \"SENSE\",\n");
			if (csaAscii.patMode == 2)
				fprintf(fp, "\t\"MatrixCoilMode\": \"GRAPPA\",\n");
			if ((csaAscii.patMode != 1) && (csaAscii.patMode != 2))
				// e.g. pure SMS (patMode=32) on XA-line: no in-plane channel reduction. Emit "None" so BIDS validator's MatrixCoilMode recommendation is satisfied without claiming an iPAT mode the scan did not use
				fprintf(fp, "\t\"MatrixCoilMode\": \"None\",\n");
			d.accelFactPE = csaAscii.parallelReductionFactorInPlane; // issue672: csa precedence over value found in DICOM (0051,1011)
			if ((csaAscii.accelFact3D < 1.01) && (csaAscii.parallelReductionFactorInPlane != (int)(d.accelFactPE)))
				printWarning("ParallelReductionFactorInPlane reported in DICOM [0051,1011] (%d) does not match CSA series value %d\n", (int)(d.accelFactPE), csaAscii.parallelReductionFactorInPlane);
		} else {
			fprintf(fp, "\t\"MatrixCoilMode\": \"None\",\n");
		}
		if ((csaAscii.patMode == 256) && (!isnan(csaAscii.accelFactTotal)) && (csaAscii.accelFactTotal > (d.accelFactPE * d.accelFactOOP)))
			d.compressedSensingFactor = csaAscii.accelFactTotal; // see dcm_qa_cs_dl
	} else {													 // e.g. Siemens Vida does not have CSA header, but has many attributes
		json_Str(fp, "\t\"ReceiveCoilActiveElements\": \"%s\",\n", d.coilElements);
		if (strcmp(d.coilElements, d.coilName) != 0)
			json_Str(fp, "\t\"CoilString\": \"%s\",\n", d.coilName);
		int phaseEncodingLines = d.phaseEncodingLines;
		if (phaseEncodingLines < 1) // support enhanced DICOM terminology
			phaseEncodingLines = d.phaseEncodingSteps;
		if ((d.manufacturer == kMANUFACTURER_SIEMENS) && (!d.is3DAcq) && (phaseEncodingLines > d.echoTrainLength) && (d.echoTrainLength > 1)) {
			// ETL is > 1, as some GE files list 1, as an example see series mr_0005 in dcm_qa_nih
			float pf = (float)phaseEncodingLines;
			if (d.accelFactPE > 1)
				pf = (float)pf / (float)d.accelFactPE; // estimate: not sure if we round up or down
			pf = (float)d.echoTrainLength / (float)pf;
			if (pf < 1.0) { // e.g. if difference between lines and echo length not all explained by iPAT (SENSE/GRAPPA)
				fprintf(fp, "\t\"PartialFourier\": %g,\n", pf);
				if (d.partialFourierDirection == kPARTIAL_FOURIER_DIRECTION_UNKNOWN) // estimated from phase lines
					d.partialFourierDirection = kPARTIAL_FOURIER_DIRECTION_PHASE;
			}
		} // compute partial Fourier: not reported in XA10, so infer
		// printf("PhaseLines=%d EchoTrainLength=%d SENSE=%g\n", d.phaseEncodingLines, d.echoTrainLength, d.accelFactPE); //n.b. we can not distinguish pF from SENSE/GRAPPA for UIH
	}
#endif
	if (d.interp3D > 1) // through-plane interpolation e.g. GE ZIP2 through-plane http://mriquestions.com/zip.html
		fprintf(fp, "\t\"Interpolation3D\": %d,\n", d.interp3D);
	// https://neurostars.org/t/repetitiontime-parameters-what-are-they-and-where-to-find-them/20020/6
	json_Float(fp, "\t\"RepetitionTimePreparation\": %g,\n", repetitionTimePreparation);
	// Philips ASL specific tags, issue533
	// Philips ASL issue 533
	/*
	//see dcm_qa_philips_asl: this works for the multi-PLD sequence, but not for other sequences. Also beware that value varies per slice, so incorrect values for descending
	if ( (d.aslFlags != kASL_FLAG_NONE) && (dti4D->triggerDelayTime[0] >= 0.0)) { //see BEP009 PET https://docs.google.com/document/d/1mqMLnxVdLwZjDd4ZiWFqjEAmOmfcModA_R535v3eQs0
		bool isMultiPLD = false;
		for (int i = 0; i < h->dim[4]; i++)
			if (dti4D->triggerDelayTime[i] != dti4D->triggerDelayTime[0])
				isMultiPLD = true;
		if (isMultiPLD) {
			fprintf(fp, "\t\"InitialPostLabelDelay\": [\n");
			for (int i = 0; i < h->dim[4]; i++) {
				if (i != 0)
					fprintf(fp, ",\n");
				if (dti4D->triggerDelayTime[i] < 0)
					break;
				fprintf(fp, "\t\t%g", dti4D->triggerDelayTime[i] / 1000.0);
			}
			fprintf(fp, "\t],\n");
		} else //if all delays are the same, write scalar
			json_Float(fp, "\t\"InitialPostLabelDelay\": %g,\n", dti4D->triggerDelayTime[0] / 1000.0);
	}
	*/
	// generic public ASL tags
	if (d.postLabelDelay > 0)
		json_Float(fp, "\t\"PostLabelingDelay\": %g,\n", float(d.postLabelDelay) / 1000.0);
	// ASL BIDS tags
	if ((d.aslFlags & kASL_FLAG_GE_CONTINUOUS) || (d.aslFlags & kASL_FLAG_GE_3DCASL))
		fprintf(fp, "\t\"ArterialSpinLabelingType\": \"CASL\",\n");
	if ((d.aslFlags & kASL_FLAG_GE_PSEUDOCONTINUOUS) || (d.aslFlags & kASL_FLAG_GE_3DPCASL))
		fprintf(fp, "\t\"ArterialSpinLabelingType\": \"PCASL\",\n");
	if (d.aslFlags & kASL_FLAG_GE_PULSED)
		fprintf(fp, "\t\"ArterialSpinLabelingType\": \"PASL\",\n");
	if (d.durationLabelPulseGE > 0) {
		json_Float(fp, "\t\"LabelingDuration\": %g,\n", d.durationLabelPulseGE / 1000.0);
		json_Float(fp, "\t\"PostLabelingDelay\": %g,\n", d.TI / 1000.0); // For GE ASL: InversionTime -> Post-label delay
		json_Float(fp, "\t\"NumberOfPointsPerArm\": %g,\n", d.numberOfPointsPerArm);
		json_Float(fp, "\t\"NumberOfArms\": %g,\n", d.numberOfArms);
	}
	if (d.numberOfExcitations > 1)
		json_Float(fp, "\t\"NumberOfExcitations\": %g,\n", d.numberOfExcitations);
	if ((d.CSA.multiBandFactor > 1) && (d.modality == kMODALITY_MR)) // AccelFactorSlice
		fprintf(fp, "\t\"MultibandAccelerationFactor\": %d,\n", d.CSA.multiBandFactor);
	json_Float(fp, "\t\"PercentPhaseFOV\": %g,\n", d.phaseFieldofView);
	json_Float(fp, "\t\"PercentSampling\": %g,\n", d.percentSampling);
	if (d.echoTrainLength > 1)											//>1 as for Siemens EPI this is 1, Siemens uses EPI factor http://mriquestions.com/echo-planar-imaging.html
		fprintf(fp, "\t\"EchoTrainLength\": %d,\n", d.echoTrainLength); // 0018,0091 Combination of partial fourier and in-plane parallel imaging
	if (d.partialFourierDirection == kPARTIAL_FOURIER_DIRECTION_PHASE)
		fprintf(fp, "\t\"PartialFourierDirection\": \"PHASE\",\n");
	if (d.partialFourierDirection == kPARTIAL_FOURIER_DIRECTION_FREQUENCY)
		fprintf(fp, "\t\"PartialFourierDirection\": \"FREQUENCY\",\n");
	if (d.partialFourierDirection == kPARTIAL_FOURIER_DIRECTION_SLICE_SELECT)
		fprintf(fp, "\t\"PartialFourierDirection\": \"SLICE_SELECT\",\n");
	if (d.partialFourierDirection == kPARTIAL_FOURIER_DIRECTION_COMBINATION)
		fprintf(fp, "\t\"PartialFourierDirection\": \"COMBINATION\",\n");
	if ((d.phaseEncodingSteps > 0) && (d.isPartialFourier) && (d.manufacturer == kMANUFACTURER_PHILIPS)) {
		// issue 377
		fprintf(fp, "\t\"PartialFourierEnabled\": \"YES\",\n");
		fprintf(fp, "\t\"PhaseEncodingStepsNoPartialFourier\": %d,\n", d.phaseEncodingSteps);
	} else if (d.phaseEncodingSteps > 0)
		fprintf(fp, "\t\"PhaseEncodingSteps\": %d,\n", d.phaseEncodingSteps);
	if (d.frequencyEncodingSteps > 0)
		fprintf(fp, "\t\"FrequencyEncodingSteps\": %d,\n", d.frequencyEncodingSteps);
	if (d.phaseEncodingStepsOutOfPlane > 0)
		fprintf(fp, "\t\"PhaseEncodingStepsOutOfPlane\": %d,\n", d.phaseEncodingStepsOutOfPlane);
	if ((d.phaseEncodingLines > 0) && (d.modality == kMODALITY_MR))
		fprintf(fp, "\t\"AcquisitionMatrixPE\": %d,\n", d.phaseEncodingLines);
	// Compute ReconMatrixPE
	//  Actual size of the *reconstructed* data in the PE dimension, which does NOT match
	//  phaseEncodingLines in the case of interpolation or phaseResolution < 100%
	//  We'll need this for generating a value for effectiveEchoSpacing that is consistent
	//  with the *reconstructed* data.
	int reconMatrixPE = d.phaseEncodingLines;
	if ((h->dim[2] > 0) && (h->dim[1] > 0)) {
		if (h->dim[1] == h->dim[2]) // phase encoding does not matter
			reconMatrixPE = h->dim[2];
		else if (d.phaseEncodingRC == 'C')
			reconMatrixPE = h->dim[2]; // see dcm_qa: NOPF_NOPAT_NOPOS_PERES100_ES0P59_BW2222_200PFOV_AP_0034
		else if (d.phaseEncodingRC == 'R')
			reconMatrixPE = h->dim[1];
	}
	if ((d.modality == kMODALITY_MR) && (reconMatrixPE > 0))
		fprintf(fp, "\t\"ReconMatrixPE\": %d,\n", reconMatrixPE);
	if ((d.accelFactPE > 1.0) && (d.manufacturer == kMANUFACTURER_PHILIPS) && strstr(d.parallelAcquisitionTechnique, "CSENSE")) {
		// see dcm_qa_cs_dl: while GE allows you to set ASSET and compressed sense, Philips reports only CSENSE
		d.compressedSensingFactor = d.accelFactPE;
		d.accelFactPE = 1.0;
		d.parallelAcquisitionTechnique[0] = '\0';
	}
	double bandwidthPerPixelPhaseEncode = d.bandwidthPerPixelPhaseEncode;
	if (bandwidthPerPixelPhaseEncode == 0.0)
		bandwidthPerPixelPhaseEncode = d.CSA.bandwidthPerPixelPhaseEncode;
	json_Float(fp, "\t\"BandwidthPerPixelPhaseEncode\": %g,\n", bandwidthPerPixelPhaseEncode);
	// if ((!d.is3DAcq) && (d.accelFactPE > 1.0)) fprintf(fp, "\t\"ParallelReductionFactorInPlane\": %g,\n", d.accelFactPE);
	// Emit whenever a real source populated the value (default sentinel is 0.0). Reporting "1.0" (no in-plane reduction) is honest and silences the BIDS validator's recommendation when (0018,9069) is present in DICOM; previous "> 1.0" gate dropped it for un-accelerated scans.
	if (d.accelFactPE >= 1.0)
		fprintf(fp, "\t\"ParallelReductionFactorInPlane\": %g,\n", d.accelFactPE);
	json_Str(fp, "\t\"ParallelAcquisitionTechnique\": \"%s\",\n", d.parallelAcquisitionTechnique);
	// https://github.com/rordenlab/dcm2niix/issues/314
	// Same ">= 1.0" policy as ParallelReductionFactorInPlane above; (0018,9155) commonly reports 1.0 for 2D acquisitions and the validator wants it stated explicitly.
	if (d.accelFactOOP >= 1.0)
		json_Float(fp, "\t\"ParallelReductionFactorOutOfPlane\": %g,\n", d.accelFactOOP); // issue672
	if (d.compressedSensingFactor > 1.0)
		json_Float(fp, "\t\"CompressedSensingFactor\": %g,\n", d.compressedSensingFactor);
	// detect if Siemens data is DeepLearning: see dcm_qa_cs_dl
	if (d.manufacturer == kMANUFACTURER_SIEMENS) {
		// DRB,DRG,DRS DeepReveal Boost,Gain,Sharp
		d.isDeepLearning = (strstr(d.imageType, "_DRB_") || strstr(d.imageType, "_DRG_") || strstr(d.imageType, "_DRS_") ||
							strstr(d.imageTypeText, "_DRB_") || strstr(d.imageTypeText, "_DRG_") || strstr(d.imageTypeText, "_DRS_"));
	}
	if (d.isDeepLearning) {
		json_Bool(fp, "\t\"DeepLearning\": %s,\n", 1);
		json_Str(fp, "\t\"DeepLearningDetails\": \"%s\",\n", d.deepLearningText);
	}
	// EffectiveEchoSpacing
	//  Siemens bandwidthPerPixelPhaseEncode already accounts for the effects of parallel imaging,
	//  interpolation, phaseOversampling, and phaseResolution, in the context of the size of the
	//  *reconstructed* data in the PE dimension
	// issue1035: UIH (0019,1028) is per *acquired* pixel, so interpolation must not shrink EES
	int bwpeMatrixPE = reconMatrixPE;
	if ((d.manufacturer == kMANUFACTURER_UIH) && (d.phaseEncodingLines > 0))
		bwpeMatrixPE = d.phaseEncodingLines;
	double effectiveEchoSpacing = 0.0;
	// next: dicm2nii's method for determining effectiveEchoSpacing if bandwidthPerPixelPhaseEncode is unknown, see issue 315
	// if ((reconMatrixPE > 0) && (bandwidthPerPixelPhaseEncode <= 0.0) && (d.CSA.sliceMeasurementDuration >= 0))
	//	effectiveEchoSpacing = d.CSA.sliceMeasurementDuration / (reconMatrixPE * 1000.0);
	if ((bwpeMatrixPE > 0) && (bandwidthPerPixelPhaseEncode > 0.0))
		effectiveEchoSpacing = 1.0 / (bandwidthPerPixelPhaseEncode * bwpeMatrixPE);
	json_Float(fp, "\t\"WaterFatShift\": %g,\n", d.waterFatShift);
	if ((effectiveEchoSpacing == 0.0) && (d.imagingFrequency > 0.0) && (d.waterFatShift != 0.0) && (d.echoTrainLength > 0) && (reconMatrixPE > 1)) {
		// in theory we could use either fieldStrength or imagingFrequency, but the former is typically provided with low precision
		// https://github.com/rordenlab/dcm2niix/issues/377
		//  EchoSpacing 1/BW/EPI_factor https://www.jiscmail.ac.uk/cgi-bin/webadmin?A2=ind1308&L=FSL&D=0&P=113520
		//  this formula from https://support.brainvoyager.com/brainvoyager/functional-analysis-preparation/29-pre-processing/78-epi-distortion-correction-echo-spacing-and-bandwidth
		//  https://neurostars.org/t/consolidating-epi-echo-spacing-and-readout-time-for-philips-scanner/4406
		/*
		ActualEchoSpacing = WaterFatShift / (ImagingFrequency * 3.4 * (EPI_Factor + 1))
		TotalReadoutTIme = ActualEchoSpacing * EPI_Factor
		EffectiveEchoSpacing = TotalReadoutTime / (ReconMatrixPE - 1)
		WaterFatShift = 2001,1022
		ImagingFrequency = 0018,0084
		EPI_Factor = 0018,0091 or 2001,1013
		ReconMatrixPE = 0028,0010 or 0028,0011 depending on 0018,1312
		*/
		float actualEchoSpacing = d.waterFatShift / (d.imagingFrequency * 3.4 * (d.echoTrainLength + 1));
		float totalReadoutTime = actualEchoSpacing * d.echoTrainLength;
		float effectiveEchoSpacingPhil = totalReadoutTime / (reconMatrixPE - 1);
		json_Float(fp, "\t\"EstimatedEffectiveEchoSpacing\": %g,\n", effectiveEchoSpacingPhil);
		fprintf(fp, "\t\"EstimatedTotalReadoutTime\": %g,\n", totalReadoutTime);
	}
	if ((d.effectiveEchoSpacingGE > 0.0) && (reconMatrixPE > 1) && (d.accelFactPE > 0.0)) {
		// TotalReadoutTime = [ ceil (PE_AcquisitionMatrix / Asset_R_factor) - 1] * ESP
		float roundFactor = 2.0;
		if (d.isPartialFourier)
			roundFactor = 4.0;
		float NotPhysicalNumberOfAcquiredPELinesGE = (ceil(1 / roundFactor * d.phaseEncodingLines / d.accelFactPE) * roundFactor);
		float NotPhysicalTotalReadOutTimeGE = (NotPhysicalNumberOfAcquiredPELinesGE - 1.0) * d.effectiveEchoSpacingGE * 0.000001;
		// printf("ASSET= %g PE_AcquisitionMatrix= %d ESP= %d TotalReadoutTimeGE= %g NumKyLineGE= %d\n",
		//	d.accelFactPE, d.phaseEncodingLines, d.effectiveEchoSpacingGE, NotPhysicalTotalReadOutTimeGE, (int)NotPhysicalNumberOfAcquiredPELinesGE);
		// json_Float(fp, "\t\"TotalReadoutTime\": %g,\n", totalReadoutTime);
		effectiveEchoSpacing = NotPhysicalTotalReadOutTimeGE / (d.phaseEncodingLines - 1);
		// if this is considered acceptable, meaningful intermediate variables can be written, this might help the end-user.
#ifdef MY_DEBUG
		fprintf(fp, "\t\"EchoSpacingMicroSecondsGE\": %d,\n", d.effectiveEchoSpacingGE);
		fprintf(fp, "\t\"NotPhysicalNumberOfAcquiredPELinesGE\": %d,\n", (int)(NotPhysicalNumberOfAcquiredPELinesGE));
		json_Float(fp, "\t\"NotPhysicalTotalReadOutTimeGE\": %g,\n", NotPhysicalTotalReadOutTimeGE);
#endif
	}
	json_Float(fp, "\t\"EffectiveEchoSpacing\": %g,\n", effectiveEchoSpacing);
	// Calculate true echo spacing (should match what Siemens reports on the console)
	// i.e., should match "echoSpacing" extracted from the ASCII CSA header, when that exists
	double trueESfactor = 1.0;
	if (d.accelFactPE > 1.0)
		trueESfactor /= d.accelFactPE;
	if (phaseOversampling > 0.0)
		trueESfactor *= (1.0 + phaseOversampling);
	float derivedEchoSpacing = 0.0;
	derivedEchoSpacing = bandwidthPerPixelPhaseEncode * trueESfactor * bwpeMatrixPE;
	if (derivedEchoSpacing != 0)
		derivedEchoSpacing = 1 / derivedEchoSpacing;
	json_Float(fp, "\t\"DerivedVendorReportedEchoSpacing\": %g,\n", derivedEchoSpacing);
	// TotalReadOutTime: Really should be called "EffectiveReadOutTime", by analogy with "EffectiveEchoSpacing".
	//  But BIDS spec calls it "TotalReadOutTime".
	//  So, we DO NOT USE EchoTrainLength, because not trying to compute the actual (physical) readout time.
	//  Rather, the point of computing "EffectiveEchoSpacing" properly is so that this
	//  "Total(Effective)ReadOutTime" can be computed straightforwardly as the product of the
	//  EffectiveEchoSpacing and the size of the *reconstructed* matrix in the PE direction.
	//  see https://fsl.fmrib.ox.ac.uk/fsl/fslwiki/topup/TopupUsersGuide#A--datain
	//  FSL definition is start of first line until start of last line.
	//  Other than the use of (n-1), the value is basically just 1.0/bandwidthPerPixelPhaseEncode.
	//  https://github.com/rordenlab/dcm2niix/issues/130
	//  https://neurostars.org/t/error-bids-validation-after-dcm2bids-conversion-repetitiontime-and-acquisitionduration-are-mutually-exclusive/30759/13
	// AcquisitionDuration (BIDS key, deprecated) sources DICOM (0018,9073); it is NOT in the BIDS timing-parameters
	// mutual-exclusion table — that constraint applies to FrameAcquisitionDuration (0018,9220), a distinct field
	// we do not currently emit. See issue #991 and the PR that introduced this gate for full context.
	if (d.manufacturer != kMANUFACTURER_UIH)
		json_Float(fp, "\t\"AcquisitionDuration\": %g,\n", d.acquisitionDuration);
	if (d.isMRS && (d.numberOfKSpaceTrajectories > 0)) // BIDS-MRS key; for imaging (0018,9093) is a shot count
		fprintf(fp, "\t\"NumberOfKSpaceTrajectories\": %d,\n", d.numberOfKSpaceTrajectories);
	if (d.isMRS) {
		// MR Spectroscopy-specific fields, matched to BIDS-MRS:
		// https://bids-specification.readthedocs.io/en/stable/modality-specific-files/magnetic-resonance-spectroscopy.html
		// Required per BIDS-MRS: ResonantNucleus, SpectrometerFrequency,
		// SpectralWidth, EchoTime. The first three land here; EchoTime
		// is emitted by the general path further down. Warn when any
		// required value is missing so the user knows the sidecar will
		// fail bids-validator.
		bool requiredMissing = false;
		// Both d.spectralWidth (CSA float) and d.dwellTime (Siemens private
		// 0021,1142 integer ns) can populate the spectral width; mrsSpectralWidthHz
		// picks the higher-precision source and is shared with the NIfTI writer
		// (saveDcm2NiiMRS at ~line 11618). Audit 2026-06-07 fix: previously
		// gated on spectralWidth > 0 only, so a file with dwellTime set but
		// spectralWidth still at sentinel would skip BIDS-MRS-required emission.
		double spectralWidth = mrsSpectralWidthHz(&d);
		if (spectralWidth > 0.0) {
			json_Float(fp, "\t\"SpectralWidth\": %.17g,\n", spectralWidth);
			json_Float(fp, "\t\"DwellTime\": %.17g,\n", 1.0 / spectralWidth);
		} else {
			requiredMissing = true;
		}
		// SpectrometerFrequency: proton (or other nucleus) resonance
		// frequency in MHz, sourced from DICOM (0018,9098) FD as
		// d.imagingFrequency. BIDS-MRS specifies an ARRAY (one entry per
		// nucleus for multi-nucleus 2D-spectral acquisitions). We currently
		// collapse to a single nucleus on parse — emit as a length-1 array
		// to match the spec and stay round-trip-equivalent to spec2nii.
		// Emit at full DICOM-stored precision (%.9g) — the 6-digit %g
		// truncated 297.219572 -> 297.22, losing parity with the source.
		if (d.imagingFrequency > 0.0)
			json_Float(fp, "\t\"SpectrometerFrequency\": [%.9g],\n", d.imagingFrequency);
		else
			requiredMissing = true;
		// ResonantNucleus: BIDS-MRS specifies a CS array (one entry per
		// nucleus). json_Str handles any quote/backslash in the DICOM CS
		// so a malformed value can't break the JSON; standard values
		// "1H" / "31P" / "13C" pass through unchanged.
		if (d.resonantNucleus[0] != '\0')
			json_Str(fp, "\t\"ResonantNucleus\": [\"%s\"],\n", d.resonantNucleus);
		else
			requiredMissing = true;
		// EchoTime is checked below at the general emission site; warn
		// here only if both stages will be silent.
		if (d.TE <= 0.0)
			requiredMissing = true;
		if (requiredMissing)
			printWarning("MRS: sidecar is missing one or more BIDS-MRS required fields (ResonantNucleus, SpectrometerFrequency, SpectralWidth, EchoTime); will fail bids-validator.\n");
		// Recommended per BIDS-MRS:
		// - NumberOfSpectralPoints = complex data points per FID (DICOM
		//   0028,9002 SpectroscopyAcquisitionDataColumns -> dataPointColumns).
		// - AcquisitionVoxelSize = SVS voxel dimensions in mm [x, y, z].
		//   Use zThick directly for the slice direction: xyzMM[3] is set
		//   to SpacingBetweenSlices when that tag is present, which
		//   over-states a single-voxel slab.
		// - NumberOfTransients = total pulse-sequence applications recorded.
		//   This is DICOM (0018,0083) NumberOfAverages * (NIfTI dim[5] when
		//   each input DICOM is one shot). For 64 single-shot DICOMs the
		//   factors are 1 * 64 = 64; for one DICOM that pre-averaged 32
		//   shots it would be 32 * 1 = 32. Both factors default to 1 when
		//   unavailable. If dim[5] later starts encoding coils instead of
		//   transients (a Phase C MRSI / coil-storage concern), the audit
		//   M1 deferral note in CLAUDE.md applies and this formula needs
		//   to switch on the dim_5 semantic.
		if (d.dataPointColumns > 0)
			fprintf(fp, "\t\"NumberOfSpectralPoints\": %d,\n", d.dataPointColumns);
		if ((d.xyzMM[1] > 0.0f) && (d.xyzMM[2] > 0.0f) && (d.zThick > 0.0f))
			// F1 pixdim-mirror: AcquisitionVoxelSize follows NIfTI pixdim
			// ordering — saveDcm2NiiMRS swaps xyzMM[1]/[2] into
			// pixdim[1]/[2] (spec2nii row1/row2 swap), so x = xyzMM[2]
			// (VoiReadoutFoV / PixelSpacing[1]) and y = xyzMM[1]
			// (VoiPhaseFoV / PixelSpacing[0]). MIRROR site: saveDcm2NiiMRS
			// pixdim assignment (grep "F1 pixdim-mirror" to locate both).
			fprintf(fp, "\t\"AcquisitionVoxelSize\": [%g, %g, %g],\n",
					d.xyzMM[2], d.xyzMM[1], d.zThick);
		int avg = (d.numberOfAverages > 0.0f) ? (int)d.numberOfAverages : 1;
		int dyn = (h != NULL && h->dim[0] >= 5 && h->dim[5] > 0) ? h->dim[5] : 1;
		int transients = avg * dyn;
		if (transients > 0)
			fprintf(fp, "\t\"NumberOfTransients\": %d,\n", transients);
		// ScanningSequence: BIDS-MRS constrains this to "SVS", "MRSI", or
		// "Unlocalized MRS" — different vocabulary from the DICOM (0018,
		// 0020) CS general path emits. Map from d.mrsAcqType when set,
		// then suppress the general emission inside the writer (the
		// general path key would otherwise collide).
		const char *mrsScan = NULL;
		if (d.mrsAcqType == kMRSAcqSingleVoxel)
			mrsScan = "SVS";
		else if (d.mrsAcqType == kMRSAcqRow || d.mrsAcqType == kMRSAcqPlane || d.mrsAcqType == kMRSAcqVolume)
			mrsScan = "MRSI";
		else
			mrsScan = "Unlocalized MRS";
		fprintf(fp, "\t\"ScanningSequence\": \"%s\",\n", mrsScan);
		// dim_5 / dim_6 / dim_7 tag declarations (BIDS-MRS): for NIfTI MRS
		// data the 5th dimension is the dynamic / averaging axis by default
		// (DIM_DYN). dim_6 / dim_7 stay implicit unless we extend the
		// writer to encode edit-on/off (DIM_EDIT) or coil (DIM_COIL) axes.
		// SVS: emit DIM_DYN even for single-dynamic series — spec2nii does
		// the same on Siemens SVS so downstream tools can rely on the tag's
		// presence (UIH SVS spec2nii omits it; we keep emitting since the
		// comparator treats `out_only` keys as informational, not parity
		// failures).
		// MRSI: do NOT emit — saveDcm2NiiMRSI writes hdr.dim[0]=4 with no
		// dynamic axis, so a `dim_5: DIM_DYN` claim contradicts the header.
		// Audit 2026-06-11 M9 (was: emitted unconditionally). spec2nii
		// omits dim_5 for all MRSI variants (UIH csi_hise, Siemens VB/VE
		// CSI, Enhanced XA CSI — verified 2026-06-11).
		const bool isMRSIDimGate = (d.mrsAcqType == kMRSAcqRow ||
									d.mrsAcqType == kMRSAcqPlane ||
									d.mrsAcqType == kMRSAcqVolume);
		if (!isMRSIDimGate)
			fprintf(fp, "\t\"dim_5\": \"DIM_DYN\",\n");
		// TransmitCoilName: BIDS-MRS recommended. spec2nii reads from the
		// CSA header; we parse (0018,1251) inside (0018,9049) MRTransmit-
		// CoilSequence directly. The general-path emission is gated on
		// !d.isMRS by absence (we don't emit TransmitCoilName outside MRS)
		// so this is the sole writer.
		if (d.transmitCoilName[0] != '\0')
			json_Str(fp, "\t\"TransmitCoilName\": \"%s\",\n", d.transmitCoilName);
		// InversionTime is BIDS-MRS strongly-recommended; spec2nii emits 0
		// even for non-IR sequences (the field signals "considered, none
		// applied"). The general-path emission at ~line 2569 only fires when
		// d.TI > 0 — bypass via fprintf so the 0.0 case still emits.
		fprintf(fp, "\t\"InversionTime\": %g,\n", (d.TI > 0.0f) ? (d.TI / 1000.0) : 0.0);
		// BIDS-MRS WaterSuppressed: required on _svs / _mrsi (true) and on
		// _mrsref (false). saveDcm2NiiMRS sets d.isMrsRef = true on both the
		// `<stem>_mrsref` companion write AND on standalone water-reference
		// acquisitions (`wrsoff` / `no_Water_Suppression` series-naming);
		// every other MRS write leaves isMrsRef = false. So the emission is
		// the negation of isMrsRef — water-ref ⇒ NOT water-suppressed.
		fprintf(fp, "\t\"WaterSuppressed\": %s,\n", d.isMrsRef ? "false" : "true");
		// BIDS-MRS VOI matrix (spec2nii standard def 'VOI') — 4x4 in patient
		// RAS coords describing the VOI box. spec2nii builds it via
		// dcm_to_nifti_orientation(IOP, VoiCenter, [VoiPhaseFoV, VoiReadoutFoV,
		// VoiThickness], (1,1,1)), which after the xyzMM[0]<->[1] swap on
		// line 90 amounts to: row1 = -IOP_row1*VoiReadoutFoV, row2 = -IOP_row2
		// *VoiPhaseFoV, row3 = +slice_normal*VoiThickness, with LPS->RAS sign
		// flip on the first two columns of the translation.
		// Emit only when both the box size (voiThickness > 0; phase/readout
		// fall back to voiThickness when partial) AND the center (hasVoiCenter
		// — explicit presence sentinel) are populated. Audit 2026-06-11 M8:
		// the prior gate `voiThickness > 0.0f` alone let a partial-CSA file
		// emit a fabricated VOI with translation `[0, 0, 0]` whenever the
		// CSA payload had VoiThickness but not VoiPosition (e.g. Enhanced
		// DICOM SlabThickness without MidSlabPosition). VoiCenterLPS was
		// zero-init by initTDICOMdata and got serialized verbatim.
		double voi[4][4];
		if (mrsVoiMatrix(&d, voi)) {
			// %.17g for full double round-trip precision — spec2nii emits at
			// numpy's default repr; the comparator is bytewise-strict on numbers.
			fprintf(fp,
					"\t\"VOI\": [[%.17g, %.17g, %.17g, %.17g], "
					"[%.17g, %.17g, %.17g, %.17g], "
					"[%.17g, %.17g, %.17g, %.17g], "
					"[0.0, 0.0, 0.0, 1.0]],\n",
					voi[0][0], voi[0][1], voi[0][2], voi[0][3],
					voi[1][0], voi[1][1], voi[1][2], voi[1][3],
					voi[2][0], voi[2][1], voi[2][2], voi[2][3]);
		}
	}
	// MR Spectroscopy acquisition type (DICOM 0018,9200). Emit only when set
	// so non-MRS sidecars are unchanged.
	switch (d.mrsAcqType) {
	case kMRSAcqSingleVoxel:
		fprintf(fp, "\t\"MRSpectroscopyAcquisitionType\": \"SINGLE_VOXEL\",\n");
		break;
	case kMRSAcqRow:
		fprintf(fp, "\t\"MRSpectroscopyAcquisitionType\": \"ROW\",\n");
		break;
	case kMRSAcqPlane:
		fprintf(fp, "\t\"MRSpectroscopyAcquisitionType\": \"PLANE\",\n");
		break;
	case kMRSAcqVolume:
		fprintf(fp, "\t\"MRSpectroscopyAcquisitionType\": \"VOLUME\",\n");
		break;
	default:
		break;
	}
	if ((d.manufacturer == kMANUFACTURER_UIH) && (effectiveEchoSpacing <= 0.0)) // issue225, issue531
		json_Float(fp, "\t\"TotalReadoutTime\": %g,\n", d.acquisitionDuration / 1000.0);
	else if ((reconMatrixPE > 0) && (effectiveEchoSpacing > 0.0))
		fprintf(fp, "\t\"TotalReadoutTime\": %g,\n", effectiveEchoSpacing * (reconMatrixPE - 1.0));
	json_Float(fp, "\t\"PixelBandwidth\": %g,\n", d.pixelBandwidth);
	if ((d.manufacturer == kMANUFACTURER_SIEMENS) && (d.dwellTime > 0) && !d.isMRS)
		fprintf(fp, "\t\"DwellTime\": %g,\n", d.dwellTime * 1E-9);
	// Phase encoding polarity
	/*
	following logic now occurs earlier to aid bids guess
		int phPos = d.CSA.phaseEncodingDirectionPositive;
		//next two conditionals updated: make GE match Siemens
		if (d.phaseEncodingGE == kGE_PHASE_ENCODING_POLARITY_UNFLIPPED)
			phPos = 1;
		if (d.phaseEncodingGE == kGE_PHASE_ENCODING_POLARITY_FLIPPED)
			phPos = 0;
	*/
	// if ((phPos >= 0) && (d.phaseEncodingRC == 'R') && (d.manufacturer == kMANUFACTURER_UIH)) phPos = 1 - phPos; //issue410
	bool isSkipPhaseEncodingAxis = d.is3DAcq;
	// Issue 371 + issue 849 + audit 2026-06-06 H2:
	// 3D acquisitions normally skip PhaseEncodingDirection because the
	// in-plane PE direction is not meaningful for volumetric MP-RAGE/SPACE.
	// EXCEPTION: 3D sequences where ETL>1 AND the scanning sequence is NOT
	// spin-echo. The !SE clause is load-bearing — Siemens SPACE / 3D TSE /
	// FLAIR-SPACE report ScanningSequence "SE\IR" with ETL~200+, and we
	// MUST keep suppressing PE for those (issue849). Restore emission for:
	//   - 3D EPI BOLD: ScanningSequence "EP", ETL>1
	//   - 3D multi-echo GRE QSM (Philips/GE): ScanningSequence "GR", ETL>1
	// All three QSM consensus reference vendors (2022) emit PE direction
	// for their multi-echo GRE QSM scans; this matches that.
	if ((d.echoTrainLength > 1) && (strstr(d.scanningSequence, "SE") == NULL))
		isSkipPhaseEncodingAxis = false;
	// issue 1024: Siemens 3D EPI WIP sequences ("vx_ep3d") report EchoTrainLength=0
	// and an uninformative ScanningSequence ("RM"), so the ETL test above misses
	// them. They do carry an EPI phase-encode readout (bandwidthPerPixelPhaseEncode
	// > 0), which 3D TSE / SPACE / FLAIR-SPACE (issue849) lack — so this stays
	// disjoint from those. Still gated on !SE. n.b. these files often omit the
	// polarity tag (0021,111C), so only the unsigned PhaseEncodingAxis is emitted.
	if ((d.is3DAcq) && (d.bandwidthPerPixelPhaseEncode > 0.0) && (strstr(d.scanningSequence, "SE") == NULL))
		isSkipPhaseEncodingAxis = false;
	if (!isSkipPhaseEncodingAxis) {
		int phPos = d.CSA.phaseEncodingDirectionPositive;
		if (((d.phaseEncodingRC == 'R') || (d.phaseEncodingRC == 'C')) && (phPos < 0)) {
			// when phase encoding axis is known but we do not know phase encoding polarity
			//  https://github.com/rordenlab/dcm2niix/issues/163
			//  This will typically correspond with InPlanePhaseEncodingDirectionDICOM
			if (d.phaseEncodingRC == 'C') // Values should be "R"ow, "C"olumn or "?"Unknown
				fprintf(fp, "\t\"PhaseEncodingAxis\": \"j\",\n");
			else if (d.phaseEncodingRC == 'R')
				fprintf(fp, "\t\"PhaseEncodingAxis\": \"i\",\n");
		}
		if (((d.phaseEncodingRC == 'R') || (d.phaseEncodingRC == 'C')) && (phPos >= 0)) {
			// printf("%ld %d %d %c %d\n", d.seriesNum, d.echoTrainLength, isSkipPhaseEncodingAxis, d.phaseEncodingRC, phPos); //test issue 371
			if (d.phaseEncodingRC == 'C') // Values should be "R"ow, "C"olumn or "?"Unknown
				fprintf(fp, "\t\"PhaseEncodingDirection\": \"j");
			else if (d.phaseEncodingRC == 'R')
				fprintf(fp, "\t\"PhaseEncodingDirection\": \"i");
			else
				fprintf(fp, "\t\"PhaseEncodingDirection\": \"?");
			// phaseEncodingDirectionPositive has one of three values: UNKNOWN (-1), NEGATIVE (0), POSITIVE (1)
			// However, DICOM and NIfTI are reversed in the j (ROW) direction
			// Equivalent to dicm2nii's "if flp(iPhase), phPos = ~phPos; end"
			// for samples see https://github.com/rordenlab/dcm2niix/issues/125
			if (phPos < 0)
				fprintf(fp, "?"); // unknown
			else if ((phPos == 0) && (d.phaseEncodingRC != 'C'))
				fprintf(fp, "-");
			else if ((d.phaseEncodingRC == 'C') && (phPos == 1) && (opts.isFlipY))
				fprintf(fp, "-");
			else if ((d.phaseEncodingRC == 'C') && (phPos == 0) && (!opts.isFlipY))
				fprintf(fp, "-");
			fprintf(fp, "\",\n");
		} // only save PhaseEncodingDirection if BOTH direction and POLARITY are known
	} // if (!isSkipPhaseEncodingAxis); skips 3D MP-RAGE/SPACE (issue849), emits for 2D + 3D ETL>1 (issue371)
	// Slice Timing UIH or GE >>>>
	// in theory, we should also report XA10 slice times here, but see series 24 of https://github.com/rordenlab/dcm2niix/issues/236
	if ((d.modality != kMODALITY_SEG) && (d.modality != kMODALITY_CT) && (d.modality != kMODALITY_PT) && (!d.is3DAcq) && (h->dim[3] > 1) && (h->dim[3] <= kMaxEPI3D) && (d.CSA.sliceTiming[1] >= 0.0) && (d.CSA.sliceTiming[0] >= 0.0)) {
		// h->dim[3] is bounded by kMaxEPI3D because d.CSA.sliceTiming is a
		// fixed-size array of that capacity; a high-slice volume that
		// somehow had timing[0]/[1] populated would otherwise read past it.
		fprintf(fp, "\t\"SliceTiming\": [\n");
		for (int i = 0; i < h->dim[3]; i++) {
			if (i != 0)
				fprintf(fp, ",\n");
			fprintf(fp, "\t\t%g", d.CSA.sliceTiming[i] / 1000.0);
		}
		fprintf(fp, "\t],\n");
	}
	// DICOM orientation and phase encoding: useful for 3D undistortion. Original DICOM values: DICOM not NIfTI space, ignores if 3D image re-oriented
	float mxOrient = 0.0;
	for (int i = 1; i < 7; i++)
		mxOrient = max(mxOrient, fabs(d.orient[i]));
	if (!isSameFloatGE(mxOrient, 0.0)) { // if set
		fprintf(fp, "\t\"ImageOrientationPatientDICOM\": [\n");
		for (int i = 1; i < 7; i++) {
			if (i != 1)
				fprintf(fp, ",\n");
			fprintf(fp, "\t\t%g", d.orient[i]);
		}
		fprintf(fp, "\t],\n");
	}
	json_Str(fp, "\t\"ImageOrientationText\": \"%s\",\n", d.imageOrientationText);
	if (d.phaseEncodingRC == 'C')
		fprintf(fp, "\t\"InPlanePhaseEncodingDirectionDICOM\": \"COL\",\n");
	if (d.phaseEncodingRC == 'R')
		fprintf(fp, "\t\"InPlanePhaseEncodingDirectionDICOM\": \"ROW\",\n");
	// Audit round-6 LOW 1: second guard was a copy of the first (both
	// checked bidsDataType), so a path that set datatype but left
	// bidsEntitySuffix empty would emit `["mrs",""]`. Check both fields.
	if ((opts.isGuessBidsFilename) && (strlen(d.CSA.bidsDataType)) && (strlen(d.CSA.bidsEntitySuffix)))
		fprintf(fp, "\t\"BidsGuess\": [\"%s\",\"%s\"],\n", d.CSA.bidsDataType, d.CSA.bidsEntitySuffix);
	// json_Str(fp, "\t\"StationName\": \"%s\",\n", d.stationName);

	if (seg)
		json_Segments(fp, seg);
	// Finish up with info on the conversion tool
	fprintf(fp, "\t\"ConversionSoftware\": \"dcm2niix\",\n");
	fprintf(fp, "\t\"ConversionSoftwareVersion\": \"%s\"\n", kDCMdate);
	// fprintf(fp, "\t\"ConversionSoftwareVersion\": \"%s\"\n", kDCMvers );kDCMdate
	fprintf(fp, "}\n");
	int writeError = ferror(fp);
	int closeError = fclose(fp);
	if (writeError || closeError) {
		printError("Unable to write BIDS sidecar %s (disk full?)\n", txtname);
		remove(txtname);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
} // nii_SaveBIDSX()

static void removeBIDSSidecar(const char *pathoutname) {
	char txtname[2048] = {""};
	strcpy(txtname, pathoutname);
	strcat(txtname, ".json");
	remove(txtname);
}

void swapEndian(struct nifti_1_header *hdr, unsigned char *im, bool isNative) {
	// swap endian from big->little or little->big
	//  must be told which is native to detect datatype and number of voxels
	//  one could also auto-detect: hdr->sizeof_hdr==348
	if (!isNative)
#if defined(USING_MGH_NIFTI_IO) || defined(USING_R)
		swap_nifti_header(hdr, 1);
#else
		swap_nifti_header(hdr);
#endif
	int nVox = 1;
	for (int i = 1; i < 8; i++)
		if (hdr->dim[i] > 1)
			nVox = nVox * hdr->dim[i];
	int bitpix = hdr->bitpix;
	int datatype = hdr->datatype;
	if (isNative)
#if defined(USING_MGH_NIFTI_IO) || defined(USING_R)
		swap_nifti_header(hdr, 1);
#else
		swap_nifti_header(hdr);
#endif
	if (datatype == DT_RGBA32)
		return;
	// n.b. do not swap 8-bit, 24-bit RGB, and 32-bit RGBA
	// DT_COMPLEX64 (datatype 32, bitpix 64) is two interleaved float32
	// values per voxel; swap as 4-byte components (2*nVox of them) — NOT
	// as a single 8-byte scalar, which would swap the real/imag pair as
	// one unit and corrupt the complex data. Audit H3.
	if (datatype == DT_COMPLEX64) {
		nifti_swap_4bytes((size_t)nVox * 2, im);
		return;
	}
	if (bitpix == 16)
		nifti_swap_2bytes(nVox, im);
	if (bitpix == 32)
		nifti_swap_4bytes(nVox, im);
	if (bitpix == 64)
		nifti_swap_8bytes(nVox, im);
}

// Init every `[0]`-slot sentinel that nii_SaveBIDSX reads as "unset"
// (`>= 0.0` sentinel arrays + the two scalar repetition-time fields). Every
// caller that builds a TDTI4D for nii_SaveBIDSX must call this — without it,
// either heap noise (malloc'd TDTI4D) or a zero-init (stack `memset(0)`) can
// trip the BEP009 PET emission gates at nii_dicom_batch.cpp:~2390-2457 and
// leak `h->dim[4]`-long zero arrays into the sidecar (audit 2026-06-07
// follow-up to 33da307 — the MRS fix was for one such case, this helper
// closes the same class of bug at the nii_SaveBIDS wrapper).
//
// Listed fields are every `[0]`-read or scalar that nii_SaveBIDSX gates on:
//   sliceOrder[0]          — `SliceTiming` emission (see L2940-ish)
//   volumeOnsetTime[0]     — `FrameTimesStart` gate (L2403)
//   decayFactor[0]         — `DecayCorrectionFactor` gate (L2390)
//   frameDuration[0]       — `FrameDuration` + `RepetitionTime` gates (L2427, 2558)
//   frameReferenceTime[0]  — `FrameReferenceTime` gate (L2441)
//   triggerDelayTime[0]    — currently dead-code path (commented at L2987) — defensive
//   intenScale[0]          — `IntensityScaleFactor` etc.
//   repetitionTimeExcitation / repetitionTimeInversion — gated via json_Float (== 0 ⇒ skip)
static void initTDTI4D(struct TDTI4D *dti4D) {
	dti4D->sliceOrder[0] = -1;
	dti4D->volumeOnsetTime[0] = -1;
	dti4D->decayFactor[0] = -1;
	dti4D->frameDuration[0] = -1;
	dti4D->frameReferenceTime[0] = -1;
	dti4D->triggerDelayTime[0] = -1.0;
	dti4D->intenScale[0] = 0.0;
	dti4D->repetitionTimeExcitation = 0.0;
	dti4D->repetitionTimeInversion = 0.0;
}

#ifndef USING_R

void nii_SaveBIDS(char pathoutname[], struct TDICOMdata d, struct TDCMopts opts, struct nifti_1_header *h, const char *filename) {
	struct TDTI4D *dti4D = (struct TDTI4D *)malloc(sizeof(struct TDTI4D));
	if (dti4D == NULL)
		return; // M1 fix (audit round-5): skip sidecar on OOM rather than NULL-deref in initTDTI4D
	initTDTI4D(dti4D);
	int bidsStatus = nii_SaveBIDSX(pathoutname, d, opts, h, filename, dti4D);
	if (opts.isCreateBIDS && (bidsStatus == EXIT_SUCCESS))
		reproinAppendProvenance(pathoutname, d, opts);
	free(dti4D);
} // nii_SaveBIDSX()

#endif

unsigned char *removeADC(struct nifti_1_header *hdr, unsigned char *inImg, int numADC) {
	// for speed we just clip the number of volumes, the realloc routine would be nice
	//  we do not want to copy input to a new smaller array since 4D DTI datasets can be huge
	//  and that would require almost twice as much RAM
	if (numADC < 1)
		return inImg;
	hdr->dim[4] = hdr->dim[4] - numADC;
	if (hdr->dim[4] < 2)
		hdr->dim[0] = 3; // e.g. 4D 2-volume DWI+ADC becomes 3D DWI if ADC is removed
	return inImg;
} // removeADC()

// #define naive_reorder_vols //for simple, fast re-ordering that consumes a lot of RAM
#ifdef naive_reorder_vols
unsigned char *reorderVolumes(struct nifti_1_header *hdr, unsigned char *inImg, int *volOrderIndex) {
	// reorder volumes to place ADC at end and (optionally) B=0 at start
	//  volOrderIndex[0] reports location of desired first volume
	//  naive solution creates an output buffer that doubles RAM usage (2 *numVol)
	int numVol = hdr->dim[4];
	int numVolBytes = hdr->dim[1] * hdr->dim[2] * hdr->dim[3] * (hdr->bitpix / 8);
	if ((!volOrderIndex) || (numVol < 1) || (numVolBytes < 1))
		return inImg;
	unsigned char *outImg = (unsigned char *)malloc(numVolBytes * numVol);
	int outPos = 0;
	for (int i = 0; i < numVol; i++) {
		memcpy(&outImg[outPos], &inImg[volOrderIndex[i] * numVolBytes], numVolBytes); // dest, src, bytes
		outPos += numVolBytes;
	} // for each volume
	free(volOrderIndex);
	free(inImg);
	return outImg;
} // reorderVolumes()
#else  // naive_reorder_vols
unsigned char *reorderVolumes(struct nifti_1_header *hdr, unsigned char *inImg, int *volOrderIndex) {
	// reorder volumes to place ADC at end and (optionally) B=0 at start
	//  volOrderIndex[0] reports location of desired first volume
	//  complicated by fact that 4D DTI data is often huge
	//  simple solutions would create an output buffer that would double RAM usage (2 *numVol)
	//  here we bubble-sort volumes in place to use numVols+1 memory
	int numVol = hdr->dim[4];
	int numVolBytes = hdr->dim[1] * hdr->dim[2] * hdr->dim[3] * (hdr->bitpix / 8);
	int *inPos = (int *)malloc(numVol * sizeof(int));
	for (int i = 0; i < numVol; i++)
		inPos[i] = i;
	unsigned char *tempVol = (unsigned char *)malloc(numVolBytes);
	for (int o = 0; o < numVol; o++) {
		int i = inPos[volOrderIndex[o]]; // input volume
		if (i == o)
			continue;														   // volume in correct order
		memcpy(&tempVol[0], &inImg[o * numVolBytes], numVolBytes);			   // make temp
		memcpy(&inImg[o * numVolBytes], &inImg[i * numVolBytes], numVolBytes); // copy volume to desire location dest, src, bytes
		memcpy(&inImg[i * numVolBytes], &tempVol[0], numVolBytes);			   // copy unsorted volume
		inPos[o] = i;
	} // for each volume
	free(inPos);
	free(volOrderIndex);
	free(tempVol);
	return inImg;
} // reorderVolumes()
#endif // naive_reorder_vols

float *bvals; // global variable for cmp_bvals
int cmp_bvals(const void *a, const void *b) {
	int ia = *(int *)a;
	int ib = *(int *)b;
	// return bvals[ia] > bvals[ib] ? -1 : bvals[ia] < bvals[ib];
	return bvals[ia] < bvals[ib] ? -1 : bvals[ia] > bvals[ib];
} // cmp_bvals()

bool isAllZeroFloat(float v1, float v2, float v3) {
	if (!isSameFloatGE(v1, 0.0))
		return false;
	if (!isSameFloatGE(v2, 0.0))
		return false;
	if (!isSameFloatGE(v3, 0.0))
		return false;
	return true;
}

int *nii_saveDTI(char pathoutname[], int nConvert, struct TDCMsort dcmSort[], struct TDICOMdata dcmList[], struct TDCMopts opts, int sliceDir, struct TDTI4D *dti4D, int *numADC, int numVol) {
	// reports non-zero if any volumes should be excluded (e.g. philip stores an ADC maps)
	*numADC = 0;
	if (opts.isOnlyBIDS)
		return NULL;
	uint64_t indx0 = dcmSort[0].indx; // first volume
	if (isnan(dcmList[indx0].patientPosition[1]))
		return NULL; // issue606 do not save bvec for non-spatial data (e.g. physio)
	int numDti = dcmList[indx0].CSA.numDti;
	if ((numDti > nConvert) && (numDti > kMaxSlice2D)) {
		printError("nii_saveDTI unable to save vectors.\n");
		return NULL;
	}
#ifdef USING_R
	ImageList *images = (ImageList *)opts.imageList;
#endif
	// https://github.com/rordenlab/dcm2niix/issues/352
	float minBvalThreshold = 6.0;
	if (dcmList[indx0].manufacturer == kMANUFACTURER_SIEMENS)
		minBvalThreshold = 50.0;
	bool allB0 = dcmList[indx0].isDiffusion;
	bool isDerived = dcmList[indx0].isDerived;
	if (dcmList[indx0].isDerived)
		allB0 = false; // e.g. FA map
	if ((numDti == numVol) && (numDti > 1))
		allB0 = false;
	if (numDti > 1)
		allB0 = false;
	if (nConvert > 1) {
		for (int i = 0; i < nConvert; i++) { // for each image
			float b0 = dcmList[dcmSort[i].indx].CSA.dtiV[0];
			if (!isSameFloat(b0, 0.0))
				allB0 = false;
		}
	}
	if ((numDti == 1) && (dti4D->S[0].V[0] > minBvalThreshold))
		allB0 = false;
	if (allB0) {
		if (opts.isVerbose)
			printMessage("Diffusion image without gradients: assuming %d volume B=0 series\n", numVol);
#ifdef USING_R
		// The image hasn't been created yet, so the attributes must be deferred
		images->addDeferredAttribute("bValues", std::vector<double>(numVol, 0.0));
		images->addDeferredAttribute("bVectors", std::vector<double>(numVol * 3, 0.0), numVol, 3);
#else
		char sep = '\t';
		if (opts.isCreateBIDS)
			sep = ' ';

#ifdef USING_DCM2NIIXFSWRAPPER
		mrifsStruct.numDti = numVol;
		mrifsStruct.tdti = (TDTI *)malloc(numVol * sizeof(TDTI));
		for (int i = 0; i < numVol; i++) {
			mrifsStruct.tdti[i].V[0] = 0;
			mrifsStruct.tdti[i].V[1] = 0;
			mrifsStruct.tdti[i].V[2] = 0;
			mrifsStruct.tdti[i].V[3] = 0;
		}
#else
		// save bval
		char txtname[2048] = {""};
		strcpy(txtname, pathoutname);
		strcat(txtname, ".bval");
		FILE *fp = fopen(txtname, "w");
		for (int i = 0; i < (numVol); i++)
			fprintf(fp, "%d%c", 0, sep);
		fprintf(fp, "\n");
		fclose(fp);
		// save bvec
		strcpy(txtname, pathoutname);
		strcat(txtname, ".bvec");
		fp = fopen(txtname, "w");
		for (int v = 0; v < (3); v++) {
			for (int i = 0; i < (numVol); i++)
				fprintf(fp, "%d%c", 0, sep);
			fprintf(fp, "\n");
		}
		fclose(fp);
#endif // USING_DCM2NIIXFSWRAPPER
#endif
	}
	if (numDti < 1)
		return NULL;
	if ((numDti < 2) && (nConvert < 2))
		return NULL;
	TDTI *vx = NULL;
	bool *isGEADCvol = NULL; // per volume: GE non-DTI image (e.g. flag 15 trace), NULL if unknown
	if (numDti > 1) {
		vx = (TDTI *)malloc(numDti * sizeof(TDTI));
		for (int i = 0; i < numDti; i++) { // for each direction
			for (int v = 0; v < 4; v++)	   // for each vector+B-value
				vx[i].V[v] = dti4D->S[i].V[v];
		}
	} else { // if (numDti == 1) {//extract DTI from different slices
		vx = (TDTI *)malloc(nConvert * sizeof(TDTI));
		isGEADCvol = (bool *)malloc(nConvert * sizeof(bool));
		numDti = 0;
		for (int i = 0; i < nConvert; i++) { // for each image
			if ((dcmList[indx0].CSA.mosaicSlices > 1) || (isSamePosition(dcmList[indx0], dcmList[dcmSort[i].indx]))) {
				int idx = dcmSort[i].indx;
				if (dcmList[idx].isBVecWorldCoordinates) // GE flag 3/4/5 synthesized vectors
					dcmList[indx0].isBVecWorldCoordinates = true;
				isGEADCvol[numDti] = (dcmList[idx].numberOfDiffusionDirectionGE == 0);
				for (int v = 0; v < 4; v++)									// for each vector+B-value
					vx[numDti].V[v] = dcmList[dcmSort[i].indx].CSA.dtiV[v]; // dcmList[indx0].CSA.dtiV[numDti][v] = dcmList[dcmSort[i].indx].CSA.dtiV[0][v];
				numDti++;
			} // for slices with repeats
		} // for each file
		dcmList[indx0].CSA.numDti = numDti; // warning structure not changed outside scope!
	}
	bool bValueVaries = false;
	for (int i = 1; i < numDti; i++) // check if all bvalues match first volume
		if (vx[i].V[0] != vx[0].V[0])
			bValueVaries = true;
	// optional: record b-values even without variability
	float minBval = vx[0].V[0];
	for (int i = 1; i < numDti; i++) // check if all bvalues match first volume
		if (vx[i].V[0] < minBval)
			minBval = vx[i].V[0];
	if (minBval > minBvalThreshold)
		bValueVaries = true;
	// start issue394: experimental, single volume per series, Siemens XA
	if (!isAllZeroFloat(vx[0].V[1], vx[0].V[2], vx[0].V[3]))
		bValueVaries = true;
	// end issue394
	if (!bValueVaries) {
		bool bVecVaries = false;
		for (int i = 1; i < numDti; i++) { // check if all bvalues match first volume
			if (vx[i].V[1] != vx[0].V[1])
				bVecVaries = true;
			if (vx[i].V[2] != vx[0].V[2])
				bVecVaries = true;
			if (vx[i].V[3] != vx[0].V[3])
				bVecVaries = true;
		}
		if (!bVecVaries) {
			free(vx);
			free(isGEADCvol);
			return NULL;
		}
		if (opts.isVerbose) {
			for (int i = 0; i < numDti; i++)
				printMessage("bxyz %g %g %g %g\n", vx[i].V[0], vx[i].V[1], vx[i].V[2], vx[i].V[3]);
		}
		// Stutters XINAPSE7 seem to save B=0 as B=2000, but these are not derived? https://github.com/rordenlab/dcm2niix/issues/182
		bool bZeroBvec = false;
		for (int i = 0; i < numDti; i++) { // check if all bvalues match first volume
			if (isAllZeroFloat(vx[i].V[1], vx[i].V[2], vx[i].V[3])) {
				vx[i].V[0] = 0;
				// printWarning("volume %d might be B=0\n", i);
				bZeroBvec = true;
			}
		}
		if (bZeroBvec)
			printWarning("Assuming volumes without gradients are actually B=0\n");
		else {
			printWarning("No bvec/bval files created. Only one B-value reported for all volumes: %g\n", vx[0].V[0]);
			free(vx);
			free(isGEADCvol);
			return NULL;
		}
	}
	// report values:
	// for (int i = 1; i < numDti; i++) //check if all bvalues match first volume
	//  printMessage("%d bval= %g bvec= %g %g %g\n",i, vx[i].V[0], vx[i].V[1], vx[i].V[2], vx[i].V[3]);
	int minB0idx = 0;
	float minB0 = vx[0].V[0];
	for (int i = 0; i < numDti; i++)
		if (vx[i].V[0] < minB0) {
			minB0 = vx[i].V[0];
			minB0idx = i;
		}
	float maxB0 = vx[0].V[0];
	for (int i = 0; i < numDti; i++)
		if (vx[i].V[0] > maxB0)
			maxB0 = vx[i].V[0];
	if (!isDerived) { // no warnings for derived data
		// for CMRR sequences unweighted volumes are not actually B=0 but they have B near zero
		if (minB0 > 50)
			printWarning("This diffusion series does not have a B0 (reference) volume\n");
		if ((!opts.isSortDTIbyBVal) && (minB0idx > 0))
			printMessage("Note: B0 not the first volume in the series (FSL eddy reference volume is %d)\n", minB0idx);
	}
	float kADCval = maxB0 + 1; // mark as unusual
	*numADC = 0;
	bvals = (float *)malloc(numDti * sizeof(float));
	int numGEwarn = 0;
	bool isGEADCseries = (dcmList[indx0].numberOfDiffusionDirectionGE == 0); // GE non-DTI
	for (int i = 0; i < numDti; i++) {
		// per volume: first image may be T2 (flag 14) not trace (flag 15); older GE T2 has bval>0, bvec=0
		bool isGEADC = isGEADCvol ? isGEADCvol[i] : isGEADCseries;
		bvals[i] = vx[i].V[0];
		// printMessage("---bxyz %g %g %g %g\n",vx[i].V[0],vx[i].V[1],vx[i].V[2],vx[i].V[3]);
		// Philips includes derived isotropic images
		// if (((dcmList[indx0].manufacturer == kMANUFACTURER_GE) || (dcmList[indx0].manufacturer == kMANUFACTURER_PHILIPS)) && (isADCnotDTI(vx[i]))) {
		if (((dcmList[indx0].manufacturer == kMANUFACTURER_GE)) && (isADCnotDTI(vx[i]))) {
			numGEwarn += 1;
			if (isGEADC) { // e.g. GE Trace where bval=900, bvec=0,0,0
				*numADC = *numADC + 1;
				// printWarning("GE ADC volume %d\n", i+1);
				bvals[i] = kADCval;
			} else
				vx[i].V[0] = 0; // e.g. GE raw B=0 where bval=900, bvec=0,0,0
		} // see issue 245, however this does impact some anonymized files where bvec but not bval removed https://neurostars.org/t/dcm2bids-after-conversion-to-bids-bvals-are-zeros/20198/11
		if (((dcmList[indx0].manufacturer == kMANUFACTURER_PHILIPS)) && (isADCnotDTI(vx[i]))) {
			*numADC = *numADC + 1;
			bvals[i] = kADCval;
			// printMessage("+++bxyz %d\n",i);
		}
		bvals[i] = bvals[i] + (0.5 * i / numDti); // add a small bias so ties are kept in sequential order
	}
	free(isGEADCvol);
	// See issue 777: removed the warning because GE DTI b=0 with bval>0 but bvec=0 (prior to version 29.1) will be handled by geCorrectBvecs()
	// if (numGEwarn > 0)
	//	printWarning("Some images had bval>0 but bvec=0 (either Trace or b=0, see issue 245)\n");
	/*if ((*numADC == numDti) || (numGEwarn == numDti)) { //issue 405: we now save bvals file for isotropic series
		//all isotropic/ADC images - no valid bvecs
		*numADC = 0;
		free(bvals);
		free(vx);
		return NULL;
	}*/
	bool isIsotropic = false;
	if ((*numADC == numDti) || (numGEwarn == numDti)) // issue 405: we now save bvals file for isotropic series
		isIsotropic = true;
	if (*numADC > 0) {
		// DWIs (i.e. short diffusion scans with too few directions to
		// calculate tensors...they typically acquire b=0 + 3 b > 0 so
		// the isotropic trace or MD can be calculated) often come as
		// b=0 and trace pairs, with the b=0 and trace in either order,
		// and often as "ORIGINAL", even though the trace is not.
		// The bval file is needed for downstream processing to know
		// * which is the b=0 and which is the trace, and
		// * what b is for the trace,
		// so dcm2niix should *always* write the bval and bvec files,
		// AND include the b for the trace for DWIs.
		// One hackish way to accomplish that is to set *numADC = 0
		// when *numADC == 1 && numDti == 2.
		// - Rob Reid, 2017-11-29.
		if ((*numADC == 1) && ((numDti - *numADC) < 2)) {
			*numADC = 0;
			printMessage("Note: this appears to be a b=0+trace DWI; ADC/trace removal has been disabled.\n");
		} else {
			if ((numDti - *numADC) < 2) {
				/*if (!dcmList[indx0].isDerived) //no need to warn if images are derived Trace/ND pair
				printWarning("No bvec/bval files created: only single value after ADC excluded\n");
				*numADC = 0;
				free(bvals);
				free(vx);
				return NULL;*/
				printMessage("Warning: Isotropic DWI series, all bvecs are zero (issue 405)\n");
				*numADC = 0;
			} else
				printMessage("Note: %d volumes appear to be ADC or trace images that will be removed to allow processing\n", *numADC);
		}
	}
	// sort ALL including ADC
	int *volOrderIndex = (int *)malloc(numDti * sizeof(int));
	for (int i = 0; i < numDti; i++)
		volOrderIndex[i] = i;
	if (opts.isSortDTIbyBVal)
		qsort(volOrderIndex, numDti, sizeof(*volOrderIndex), cmp_bvals);
	else if (*numADC > 0) {
		int o = 0;
		for (int i = 0; i < numDti; i++) {
			if (bvals[i] < kADCval) {
				volOrderIndex[o] = i;
				o++;
			} // if not ADC
		} // for each volume
	} // if sort else if has ADC
	free(bvals);
	// save VX as sorted
	TDTI *vxOrig = (TDTI *)malloc(numDti * sizeof(TDTI));
	for (int i = 0; i < numDti; i++)
		vxOrig[i] = vx[i];
	// remove ADC
	numDti = numDti - *numADC;
	free(vx);
	vx = (TDTI *)malloc(numDti * sizeof(TDTI));
	for (int i = 0; i < numDti; i++)
		vx[i] = vxOrig[volOrderIndex[i]];
	free(vxOrig);
	// if no ADC or sequential, the is no need to re-order volumes
	bool isSequential = true;
	for (int i = 1; i < (numDti + *numADC); i++)
		if (volOrderIndex[i] <= volOrderIndex[i - 1])
			isSequential = false;
	if (isSequential) {
		free(volOrderIndex);
		volOrderIndex = NULL;
	}
	if (!isSequential)
		printMessage("DTI volumes re-ordered by ascending b-value\n");
#ifdef RAW_BVEC // save raw bvecs as reported by DICOM, not rotated to image space
	char txtname[2048] = {""};
	strcpy(txtname, pathoutname);
	strcat(txtname, ".rvec");
	FILE *fp = fopen(txtname, "w");
	for (int i = 0; i < numDti; i++)
		fprintf(fp, "%g\t", vx[i].V[1]);
	fprintf(fp, "\n");
	for (int i = 0; i < numDti; i++)
		fprintf(fp, "%g\t", vx[i].V[2]);
	fprintf(fp, "\n");
	for (int i = 0; i < numDti; i++)
		fprintf(fp, "%g\t", vx[i].V[3]);
	fprintf(fp, "\n");
	fclose(fp);
#endif
	dcmList[indx0].CSA.numDti = numDti; // warning structure not changed outside scope!
	geCorrectBvecs(&dcmList[indx0], sliceDir, vx, opts.isVerbose);
	siemensPhilipsCorrectBvecs(&dcmList[indx0], sliceDir, vx, opts.isVerbose);
	if (dcmList[indx0].CSA.numDti < 1) { // issue449
		free(vx);
		return NULL;
	}
	if (!opts.isFlipY) { //! FLIP_Y&& (dcmList[indx0].CSA.mosaicSlices < 2) mosaics are always flipped in the Y direction
		// the order of rows is flipped: flip the y-polarity
		for (int i = 0; i < (numDti); i++) {
			if (fabs(vx[i].V[2]) > FLT_EPSILON)
				vx[i].V[2] = -vx[i].V[2];
		} // for each direction
		// less intuitively: we have now flipped the determinant, so we must swap the x-polarity
		for (int i = 0; i < (numDti); i++) {
			if (fabs(vx[i].V[1]) > FLT_EPSILON)
				vx[i].V[1] = -vx[i].V[1];
		} // for each direction
	} // if not a mosaic

#ifdef USING_DCM2NIIXFSWRAPPER
	  //  make adjustments for MGH bvecs output
	for (int i = 0; i < (numDti); i++) {
		if (sliceDir < 0) {
			// at this point, bvecs output is calculated as not isFlipY, assuming isFlipZ, determinant is positive.
			// So, bvecs first column is reversed for FSL.
			// MGH conversion: not isFlipY, slice direction not flipped, determinant is negative,
			// 1. we need to reverse bvecs column 1 back,
			// 2. also need to reverse bvecs column 3

			float tmp = vx[i].V[1];
			vx[i].V[1] = -vx[i].V[1];
			if (getenv("DCM2NIIXFSWRAPPER_DEBUG") != NULL && strcmp(getenv("DCM2NIIXFSWRAPPER_DEBUG"), "yes") == 0) {
				if (i < 6)
					printf("nii_saveDTI() (BVECS_DEBUG) (mgh adj. sliceDir < 0) flip bvecs sign column 1: %f => %f\n", tmp, vx[i].V[1]);
			}

			if (fabs(vx[i].V[3]) > FLT_EPSILON) {
				tmp = vx[i].V[3];
				vx[i].V[3] = -vx[i].V[3];
				if (getenv("DCM2NIIXFSWRAPPER_DEBUG") != NULL && strcmp(getenv("DCM2NIIXFSWRAPPER_DEBUG"), "yes") == 0) {
					if (i < 6)
						printf("nii_saveDTI() (BVECS_DEBUG) (mgh adj. sliceDir < 0) flip bvecs sign column 3: %f => %f\n", tmp, vx[i].V[3]);
				}
			}
		} else if (abs(sliceDir) == kSliceOrientMosaicNegativeDeterminant) {
			// swap signs for every column
			for (int j = 1; j < 4; j++) {
				if (fabs(vx[i].V[j]) > FLT_EPSILON) {
					float tmp = vx[i].V[j];
					vx[i].V[j] = -vx[i].V[j];
					if (getenv("DCM2NIIXFSWRAPPER_DEBUG") != NULL && strcmp(getenv("DCM2NIIXFSWRAPPER_DEBUG"), "yes") == 0) {
						if (i < 6)
							printf("nii_saveDTI() (BVECS_DEBUG) (mgh adj. abs(sliceDir) == kSliceOrientMosaicNegativeDeterminant) flip bvecs sign column j: %f => %f\n", tmp, vx[i].V[j]);
					}
				}
			}
		} else // sliceDir >= 0 && abs(sliceDir) != kSliceOrientMosaicNegativeDeterminant
		{
			// MGH conversion: not flip Y, image determinant is positive, bvecs first column is reversed for FSL.
			// So, we need to flip bvecs first column.
			if (fabs(vx[i].V[1]) > FLT_EPSILON) {
				float tmp = vx[i].V[1];
				vx[i].V[1] = -vx[i].V[1];
				if (getenv("DCM2NIIXFSWRAPPER_DEBUG") != NULL && strcmp(getenv("DCM2NIIXFSWRAPPER_DEBUG"), "yes") == 0) {
					if (i < 6)
						printf("nii_saveDTI() (BVECS_DEBUG) (mgh adj. abs(sliceDir) != kSliceOrientMosaicNegativeDeterminant) flip bvecs sign column 1: %f => %f\n", tmp, vx[i].V[1]);
				}
			}
		}
	} // for each direction

	mrifsStruct.numDti = numDti;
	mrifsStruct.tdti = (TDTI *)malloc(numDti * sizeof(TDTI));
	for (int i = 0; i < numDti; i++) {
		mrifsStruct.tdti[i].V[0] = vx[i].V[0];
		mrifsStruct.tdti[i].V[1] = vx[i].V[1];
		mrifsStruct.tdti[i].V[2] = vx[i].V[2];
		mrifsStruct.tdti[i].V[3] = vx[i].V[3];
	}
#endif

	if (opts.isVerbose) {
		for (int i = 0; i < (numDti); i++) {
			printMessage("%d\tB=\t%g\tVec=\t%g\t%g\t%g\n", i, vx[i].V[0], vx[i].V[1], vx[i].V[2], vx[i].V[3]);
		} // for each direction
	}
	// printMessage("%f\t%f\t%f",dcmList[indx0].CSA.dtiV[1][1],dcmList[indx0].CSA.dtiV[1][2],dcmList[indx0].CSA.dtiV[1][3]);
#ifdef USING_R
	std::vector<double> bValues(numDti);
	std::vector<double> bVectors(numDti * 3);
	for (int i = 0; i < numDti; i++) {
		bValues[i] = vx[i].V[0];
		for (int j = 0; j < 3; j++)
			bVectors[i + j * numDti] = vx[i].V[j + 1];
	}
	// The image hasn't been created yet, so the attributes must be deferred
	images->addDeferredAttribute("bValues", bValues);
	images->addDeferredAttribute("bVectors", bVectors, numDti, 3);
#else
	if (opts.saveFormat != kSaveFormatNIfTI) {
		if (numDti < kMaxDTI4D) {
			dcmList[indx0].CSA.numDti = numDti;
			for (int i = 0; i < numDti; i++) // for each direction
				for (int v = 0; v < 4; v++)	 // for each vector+B-value
					dti4D->S[i].V[v] = vx[i].V[v];
		}
		free(vx);
		return volOrderIndex;
	}

#ifndef USING_DCM2NIIXFSWRAPPER
	char txtname[2048] = {""};
	strcpy(txtname, pathoutname);
	strcat(txtname, ".bval");
	// printMessage("Saving DTI %s\n",txtname);
	FILE *fp = fopen(txtname, "w");
	if (fp == NULL) {
		free(vx);
		return volOrderIndex;
	}
	for (int i = 0; i < (numDti - 1); i++) {
		if (opts.isCreateBIDS) {
			fprintf(fp, "%g ", vx[i].V[0]);
		} else {
			fprintf(fp, "%g\t", vx[i].V[0]);
		}
	}
	fprintf(fp, "%g\n", vx[numDti - 1].V[0]);
	fclose(fp);
#endif
	if (isIsotropic) { // issue 405: ISOTROPIC images have bval but not bvec
		free(vx);
		return volOrderIndex;
	}

#ifndef USING_DCM2NIIXFSWRAPPER
	strcpy(txtname, pathoutname);
	if (dcmList[indx0].isVectorFromBMatrix)
		strcat(txtname, ".mvec");
	else
		strcat(txtname, ".bvec");
	// printMessage("Saving DTI %s\n",txtname);
	fp = fopen(txtname, "w");
	if (fp == NULL) {
		free(vx);
		return volOrderIndex;
	}
	for (int v = 1; v < 4; v++) {
		for (int i = 0; i < (numDti - 1); i++) {
			if (opts.isCreateBIDS) {
				fprintf(fp, "%g ", vx[i].V[v]);
			} else {
				fprintf(fp, "%g\t", vx[i].V[v]);
			}
		}
		fprintf(fp, "%g\n", vx[numDti - 1].V[v]);
	}
	fclose(fp);
#endif
#endif

	free(vx);
	return volOrderIndex;
} // nii_saveDTI()

float sqr(float v) {
	return v * v;
} // sqr()

#ifdef newTilt			   // see issue 254
float vec3Length(vec3 v) { // normalize vector length
	return sqrt((v.v[0] * v.v[0]) + (v.v[1] * v.v[1]) + (v.v[2] * v.v[2]));
}

float vec3maxMag(vec3 v) { // return signed vector with maximum magnitude
	float mx = v.v[0];
	if (fabs(v.v[1]) > fabs(mx))
		mx = v.v[1];
	if (fabs(v.v[2]) > fabs(mx))
		mx = v.v[2];
	return mx;
}

vec3 makePositive(vec3 v) {
	// we do not no order of cross product or order of instance number (e.g. head->foot, foot->head)
	//  this function matches the polarity of slice direction inferred from patient position and image orient
	vec3 ret = v;
	if (vec3maxMag(v) >= 0.0)
		return ret;
	ret.v[0] = -ret.v[0];
	ret.v[1] = -ret.v[1];
	ret.v[2] = -ret.v[2];
	return ret;
}

void vecRep(vec3 v) { // normalize vector length
	printMessage("[%g %g %g]\n", v.v[0], v.v[1], v.v[2]);
}

// Slice step s minimizing the worst error max_k |k s - pos[k]| with slice 0 fixed
// (pos[0] = 0, ascending): for unequal spacing it is never worse than the mean or
// the first gap ([0,2,3,4,10]: s = 2, worst 2 mm; the mean 2.5 gives 3.5 mm).
// The error is convex in s: ternary search.
static float minimaxSliceStep(const float *pos, int n) {
	if (n < 2)
		return 0.0f;
	float lo = INFINITY, hi = 0.0f;
	for (int k = 1; k < n; k++) {
		lo = fminf(lo, pos[k] / k);
		hi = fmaxf(hi, pos[k] / k);
	}
	auto worst = [&](float step) {
		float e = 0.0f;
		for (int k = 1; k < n; k++)
			e = fmaxf(e, fabsf(k * step - pos[k]));
		return e;
	};
	for (int i = 0; i < 100; i++) {
		float a = lo + (hi - lo) / 3, b = hi - (hi - lo) / 3;
		if (worst(a) <= worst(b))
			hi = b;
		else
			lo = a;
	}
	return 0.5f * (lo + hi);
}

// Precise method for determining gantry tilt
//  rationale:
//  gantry tilt (0018,1120) is optional
//  some tools may correct gantry tilt but not reset 0018,1120
//  0018,1120 might be saved at low precision (though patientPosition, orient might be as well)
// https://github.com/rordenlab/dcm2niix/issues/253
float computeGantryTiltPrecise(struct TDICOMdata d1, struct TDICOMdata d2, int isVerbose) {
	float ret = 0.0;
	if (isNanPosition(d1))
		return ret;
	vec3 slice_vector = setVec3(d2.patientPosition[1] - d1.patientPosition[1],
								d2.patientPosition[2] - d1.patientPosition[2],
								d2.patientPosition[3] - d1.patientPosition[3]);
	float len = vec3Length(slice_vector);
	if (isSameFloat(len, 0.0)) {
		slice_vector = setVec3(d1.patientPositionLast[1] - d1.patientPosition[1],
							   d1.patientPositionLast[2] - d1.patientPosition[2],
							   d1.patientPositionLast[3] - d1.patientPosition[3]);
		len = vec3Length(slice_vector);
		if (isSameFloat(len, 0.0))
			return ret;
	}
	if (isnan(slice_vector.v[0]))
		return ret;
	slice_vector = makePositive(slice_vector);
	vec3 read_vector = setVec3(d1.orient[1], d1.orient[2], d1.orient[3]);
	vec3 phase_vector = setVec3(d1.orient[4], d1.orient[5], d1.orient[6]);
	vec3 slice_vector90 = crossProduct(read_vector, phase_vector); // perpendicular
	slice_vector90 = makePositive(slice_vector90);
	float len90 = vec3Length(slice_vector90);
	if (isSameFloat(len90, 0.0))
		return ret;
	float dotX = dotProduct(slice_vector90, slice_vector);
	float cosX = dotX / (len * len90);
	float degX = acos(cosX) * (180.0 / M_PI); // arccos, radian -> degrees
	if (!isSameFloatGE(cosX, 1.0))
		ret = degX;
	if ((isSameFloat(ret, 0.0)) && (isSameFloat(ret, d1.gantryTilt)))
		return 0.0;
	// determine if gantry tilt is positive or negative
	vec3 signv = crossProduct(slice_vector, slice_vector90);
	float sign = vec3maxMag(signv);
	if (isSameFloatGE(ret, 0.0))
		return 0.0; // parallel vectors
	if (sign > 0.0)
		ret = -ret; // the length of len90 was negative, negative gantry tilt
					// while (ret >= 89.99) ret -= 90;
					// while (ret <= -89.99) ret += 90;
	if (isSameFloatGE(ret, 0.0))
		return 0.0;
	if ((isVerbose) || (isnan(ret))) {
		printMessage("Gantry Tilt Parameters (see issue 253)\n");
		printMessage(" Read =");
		vecRep(read_vector);
		printMessage(" Phase =");
		vecRep(phase_vector);
		printMessage(" CrossReadPhase =");
		vecRep(slice_vector90);
		printMessage(" Slice =");
		vecRep(slice_vector);
	}
	printMessage("Gantry Tilt based on 0018,1120 %g, estimated from slice vector %g\n", d1.gantryTilt, ret);
	return ret;
}
#endif // newTilt //see issue 254

float intersliceDistance(struct TDICOMdata d1, struct TDICOMdata d2) {
	// some MRI scans have gaps between slices, some CT have overlapping slices. Comparing adjacent slices provides measure for dx between slices
	if (isNanPosition(d1) || isNanPosition(d2))
		return d1.xyzMM[3];
	float tilt = 1.0;
	// printMessage("0020,0032 %g %g %g -> %g %g %g\n",d1.patientPosition[1],d1.patientPosition[2],d1.patientPosition[3],d2.patientPosition[1],d2.patientPosition[2],d2.patientPosition[3]);
	if (d1.gantryTilt != 0)
		tilt = (float)cos(d1.gantryTilt * M_PI / 180); // for CT scans with gantry tilt, we need to compute distance between slices, not distance along bed
	return tilt * sqrt(sqr(d1.patientPosition[1] - d2.patientPosition[1]) +
					   sqr(d1.patientPosition[2] - d2.patientPosition[2]) +
					   sqr(d1.patientPosition[3] - d2.patientPosition[3]));
} // intersliceDistance()

// #define myInstanceNumberOrderIsNotSpatial
// instance number is virtually always ordered based on spatial position.
//  interleaved/multi-band conversion will be disrupted if instance number refers to temporal order
//  these functions reorder images based on spatial position
//  this situation is exceptionally rare, and there is a performance penalty
//  further, there may be unintended consequences.
//  Therefore, use of myInstanceNumberOrderIsNotSpatial is NOT recommended
//  a better solution is to fix the sequences that generated those files
//  as such images will probably disrupt most tools.
//  This option is only to salvage borked data.
//  This code has also not been tested on data stored in TXYZ rather than XYZT order
// #ifdef myInstanceNumberOrderIsNotSpatial

float intersliceDistanceSigned(struct TDICOMdata d1, struct TDICOMdata d2) {
	// Compute the signed slice position on the through-slice axis
	//  https://nipy.org/nibabel/dicom/dicom_orientation.html#working-out-the-z-coordinates-for-a-set-of-slices
	//  https://itk.org/pipermail/insight-users/2003-September/004762.html
	// reports distance between two slices, signed as 2nd slice can be in front or behind 1st
	vec3 slice_vector = setVec3(d2.patientPosition[1] - d1.patientPosition[1],
								d2.patientPosition[2] - d1.patientPosition[2],
								d2.patientPosition[3] - d1.patientPosition[3]);
	float len = vec3Length(slice_vector);
	if (isSameFloat(len, 0.0))
		return len;
	if (d1.gantryTilt != 0)
		len = len * cos(d1.gantryTilt * M_PI / 180);
	vec3 read_vector = setVec3(d1.orient[1], d1.orient[2], d1.orient[3]);
	vec3 phase_vector = setVec3(d1.orient[4], d1.orient[5], d1.orient[6]);
	vec3 slice_vector90 = crossProduct(read_vector, phase_vector); // perpendicular
	float dot = dotProduct(slice_vector90, slice_vector);
	if (dot < 0.0)
		return -len;
	return len;
}

// https://stackoverflow.com/questions/36714030/c-sort-float-array-while-keeping-track-of-indices/36714204
struct TFloatSort {
	float position;
	int volume, index;
};

int compareTFloatSort(const void *a, const void *b) {
	struct TFloatSort *a1 = (struct TFloatSort *)a;
	struct TFloatSort *a2 = (struct TFloatSort *)b;
	if ((*a1).volume > (*a2).volume)
		return 1;
	if ((*a1).volume < (*a2).volume)
		return -1;
	if ((*a1).position > (*a2).position)
		return 1;
	if ((*a1).position < (*a2).position)
		return -1;
	// if value is tied, retain index order (useful for TXYZ images?)
	if ((*a1).index > (*a2).index)
		return 1;
	if ((*a1).index < (*a2).index)
		return -1;
	return 0;
} // compareTFloatSort()

int isSameFloatT(float a, float b, float tolerance) {
	return (fabs(a - b) <= tolerance);
}

bool ensureSequentialSlicePositions(int d3, int d4, struct TDCMsort dcmSort[], struct TDICOMdata dcmList[], int verbose) {
	// ensure slice position is sequential: either ascending [1 2 3] or descending [3 2 1], not [1 3 2], [3 1 2] etc.
	// n.b. as currently designed, this will force swapDim3Dim4() for 4D data
	int nConvert = d3 * d4;
	if (d3 < 3)
		return true; // always consistent
	// first pass: check order: issue 622
	int i = 0;
	bool isSequential = true;
	for (int t = 0; t < d4; t++) { // for each volume
		float dx = intersliceDistanceSigned(dcmList[dcmSort[i].indx], dcmList[dcmSort[i + 1].indx]);
		for (int z = 0; z < d3; z++) { // for slice
			if (z > 0) {
				float dx2 = intersliceDistanceSigned(dcmList[dcmSort[i - 1].indx], dcmList[dcmSort[i].indx]);
				if (!isSameFloatT(dx, dx2, kSliceTolerance))
					isSequential = false;
			} // if not 1st slice (which does not have prior slice)
			i++;
		} // for each slice
	} // for each volume
	if (isSequential)
		return true;
	// second pass: fix if required (still re-sort; only the warning is noise for
	// derived maps, whose instance order is routinely non-spatial)
	if (!dcmList[dcmSort[0].indx].isDerived)
		printWarning("Instance Number (0020,0013) order is not spatial.\n");
	TFloatSort *floatSort = (TFloatSort *)malloc(nConvert * sizeof(TFloatSort));
	int minVol = dcmList[dcmSort[0].indx].rawDataRunNumber;
	int maxVol = minVol;
	int maxVolNotADC = -1;
	int minInstance = dcmList[dcmSort[0].indx].imageNum;
	int maxInstance = minInstance;
	int maxPhase = 1; // Philips Multi-Phase
	int idxFrame1 = 0;
	int nFrameIs1 = 0;
	for (int i = 0; i < nConvert; i++) {
		int vol = dcmList[dcmSort[i].indx].rawDataRunNumber;
		if (dcmList[dcmSort[i].indx].frameNum == 1) {
			nFrameIs1++;
			idxFrame1 = i;
		}
		minVol = min(minVol, vol);
		maxVol = max(maxVol, vol);
		if (vol < kMaxDTI4D)
			maxVolNotADC = max(maxVolNotADC, vol);
		int instance = dcmList[dcmSort[i].indx].imageNum;
		minInstance = min(minInstance, instance);
		maxInstance = max(maxInstance, instance);
		maxPhase = max(maxPhase, dcmList[dcmSort[i].indx].phaseNumber);
	}
	if (nFrameIs1 > 1) {
		// all samples of ReferencedFrameNumber (0008,1160) should have identical ImagePositionPatient
		float maxDx = 0.0;
		for (int i = 0; i < idxFrame1; i++) {
			if (dcmList[dcmSort[i].indx].frameNum != 1)
				continue;
			float dx = fabs(intersliceDistanceSigned(dcmList[dcmSort[i].indx], dcmList[dcmSort[idxFrame1].indx]));
			maxDx = max(dx, maxDx);
		}
		if (!isSameFloatGE(0.0, maxDx)) {
			printError("%d images report ReferencedFrameNumber (0008,1160) of 1, but ImagePositionPatient varies by %gmm (issue 888).\n", nFrameIs1, maxDx);
		}
	}
	bool isUseFrameReferenceTimeForVolume = false;
	if (dcmList[dcmSort[0].indx].frameReferenceTime >= 0.0)
		isUseFrameReferenceTimeForVolume = true;
	bool isUseInstanceNumberForVolume = false;
	if ((!isUseFrameReferenceTimeForVolume) && (d4 > 1) && (maxPhase == 1) && (minVol == maxVolNotADC) && (minInstance < maxInstance)) {
		printWarning("Volume number does not vary (0019,10A2; 0020,0100; 2005,1063; 2005,1413), assuming meaningful instance number (0020,0013).\n");
		isUseInstanceNumberForVolume = true;
	}
	bool isVerbose = (verbose > 1); // issue533
	if (isVerbose)
		printMessage("Ranges volume %d..%d instance %d..%d\n", minVol, maxVolNotADC, minInstance, maxInstance); // TODO
	bool isASL = (dcmList[dcmSort[0].indx].aslFlags != kASL_FLAG_NONE);
	// we will renumber volumes for Philips ASL (Contrast/Label, phase) and DWI (derived trace)
	int minVolOut = kMaxDTI4D + 1;
	int maxVolOut = -1;
	bool isUsePhaseForVol = false;
	if ((!isASL) && (minVol == maxVol) && (maxPhase > 1))
		isUsePhaseForVol = true; // e.g. TurboQUASAR
	bool isPhaseIsBValNumber = false;
	if ((!isASL) && (minVol < maxVol) && (maxPhase > 1))
		isPhaseIsBValNumber = true; // DWI track both gradient number and vector number issue 546
	if (isVerbose)
		printMessage("InstanceNumber\tPosition\tVolume\tRepeat\tASLlabel\tPhase\tTriggerTime\n");
	for (int i = 0; i < nConvert; i++) {
		int vol = dcmList[dcmSort[i].indx].rawDataRunNumber;
		int rawvol = vol;
		int instance = dcmList[dcmSort[i].indx].imageNum;
		int phase = max(1, dcmList[dcmSort[i].indx].phaseNumber);
		int refTime = (int)dcmList[dcmSort[i].indx].frameReferenceTime; // issue577: refTime in ms, so int conversion sufficient
		if (isUsePhaseForVol)
			vol = phase;
		if (isPhaseIsBValNumber)
			vol += phase * maxVol;
		int isAslLabel = dcmList[dcmSort[i].indx].aslFlags == kASL_FLAG_PHILIPS_LABEL;
		float dx = intersliceDistanceSigned(dcmList[dcmSort[0].indx], dcmList[dcmSort[i].indx]);
		if (isASL) {
#ifdef myMatchEnhanced00209157 // issue533: make classic DICOMs match enhanced DICOM volume order
			// disk order: slice < repeat < phase < label/control
			vol += (phase - 1) * maxVol;
			if (isAslLabel)
				vol += maxPhase * maxVol;
#else
			//"temporal" disk order: slice < phase < label/control < repeat : should match instance number
			vol = phase;
			if (isAslLabel)
				vol += maxPhase;
			vol += (rawvol - 1) * (2 * maxPhase);
#endif
		}
		if (isUseInstanceNumberForVolume)
			vol = instance;
		if (isVerbose) // only report slice data for logorrheic verbosity
			printMessage("%d\t%g\t%d\t%d\t%d\t%d\t%g\n", instance, dx, vol, rawvol, isAslLabel, phase, dcmList[dcmSort[i].indx].triggerDelayTime);
		if (vol > kMaxDTI4D) // issue529 Philips derived Trace/ADC embedded into DWI
			vol = maxVol + 1;
		if (isUseFrameReferenceTimeForVolume)
			vol = refTime;
		minVolOut = min(minVolOut, vol);
		maxVolOut = max(maxVolOut, vol);
		floatSort[i].volume = vol;
		floatSort[i].position = dx;
		floatSort[i].index = i;
	}
	// n.b. should we change dim[3] and dim[4] if number of volumes = dim[3]?
	if (isUseFrameReferenceTimeForVolume)
		printWarning("Reordering volumes based on FrameReferenceTime (0054,1300; issue 577)\n");
	else if ((!isPhaseIsBValNumber) && ((maxVolOut - minVolOut + 1) != d4))
		printError("Check sorted order: 4D dataset has %d volumes, but volume index ranges from %d..%d\n", d4, minVolOut, maxVolOut);
	TDCMsort *dcmSortIn = (TDCMsort *)malloc(nConvert * sizeof(TDCMsort));
	for (int i = 0; i < nConvert; i++)
		dcmSortIn[i] = dcmSort[i];
	qsort(floatSort, nConvert, sizeof(struct TFloatSort), compareTFloatSort); // sort based on series and image numbers....
	for (int i = 0; i < nConvert; i++)
		dcmSort[i] = dcmSortIn[floatSort[i].index];
	free(floatSort);
	free(dcmSortIn);
	return false;
} // ensureSequentialSlicePositions()

void swapDim3Dim4(int d3, int d4, struct TDCMsort dcmSort[]) {
	// swap space and time: input A0,A1...An,B0,B1...Bn output A0,B0,A1,B1,...
	int nConvert = d3 * d4;
	TDCMsort *dcmSortIn = (TDCMsort *)malloc(nConvert * sizeof(TDCMsort));
	for (int i = 0; i < nConvert; i++)
		dcmSortIn[i] = dcmSort[i];
	int i = 0;
	for (int b = 0; b < d3; b++)
		for (int a = 0; a < d4; a++) {
			int k = (a * d3) + b;
			// printMessage("%d -> %d %d ->%d\n",i,a, b, k);
			dcmSort[k] = dcmSortIn[i];
			i++;
		}
	free(dcmSortIn);
} // swapDim3Dim4()

bool intensityScaleVaries(int nConvert, struct TDCMsort dcmSort[], struct TDICOMdata dcmList[]) {
	// detect whether some DICOM images report different intensity scaling
	// some Siemens PET scanners generate 16-bit images where slice has its own scaling factor.
	//  since NIfTI provides a single scaling factor for each file, these images require special consideration
	if (nConvert < 2)
		return false;
	int dt = dcmList[dcmSort[0].indx].bitsAllocated;
	float iScale = dcmList[dcmSort[0].indx].intenScale;
	float iInter = dcmList[dcmSort[0].indx].intenIntercept;
	for (int i = 1; i < nConvert; i++) { // stack additional images
		uint64_t indx = dcmSort[i].indx;
		if (dcmList[indx].bitsAllocated != dt)
			return true;
		if (fabs(dcmList[indx].intenScale - iScale) > FLT_EPSILON)
			return true;
		if (fabs(dcmList[indx].intenIntercept - iInter) > FLT_EPSILON)
			return true;
	}
	return false;
} // intensityScaleVaries()

bool bitDepthVaries(int nConvert, struct TDCMsort dcmSort[], struct TDICOMdata dcmList[]) {
	// detect whether some DICOM images report different intensity scaling
	// some Siemens PET scanners generate 16-bit images where slice has its own scaling factor.
	//  since NIfTI provides a single scaling factor for each file, these images require special consideration
	if (nConvert < 2)
		return false;
	int dt = dcmList[dcmSort[0].indx].bitsAllocated;
	for (int i = 1; i < nConvert; i++) { // stack additional images
		uint64_t indx = dcmSort[i].indx;
		if (dcmList[indx].bitsAllocated != dt)
			return true;
	}
	return false;
} // bitDepthVaries()

/*unsigned char * nii_bgr2rgb(unsigned char* bImg, struct nifti_1_header *hdr) {
 //DICOM planarappears to be BBB..B,GGG..G,RRR..R, NIfTI RGB saved in planes RRR..RGGG..GBBBB..B
 // see http://www.barre.nom.fr/medical/samples/index.html US-RGB-8-epicard
 if (hdr->datatype != DT_RGB24) return bImg;
 int dim3to7 = 1;
 for (int i = 3; i < 8; i++)
 if (hdr->dim[i] > 1) dim3to7 = dim3to7 * hdr->dim[i];
 int sliceBytes24 = hdr->dim[1]*hdr->dim[2] * hdr->bitpix/8;
 int sliceBytes8 = hdr->dim[1]*hdr->dim[2];
 //Byte bImg[ bSz ];
 //[img getBytes:&bImg length:bSz];
 unsigned char slice24[sliceBytes24];
 int sliceOffsetR = 0;
 for (int sl = 0; sl < dim3to7; sl++) { //for each 2D slice
 memcpy(&slice24, &bImg[sliceOffsetR], sliceBytes24);
 memcpy( &bImg[sliceOffsetR], &slice24[sliceBytes8*2], sliceBytes8);
 sliceOffsetR += sliceBytes8;
 memcpy( &bImg[sliceOffsetR], &slice24[sliceBytes8], sliceBytes8);
 sliceOffsetR += sliceBytes8;
 memcpy( &bImg[sliceOffsetR], &slice24[0], sliceBytes8);
 sliceOffsetR += sliceBytes8;
 } //for each slice
 return bImg;
 } */

void niiDeleteFnm(const char *outname, const char *ext) {
	char niiname[2048] = {""};
	snprintf(niiname, sizeof(niiname), "%s%s", outname, ext);
	if (is_fileexists(niiname))
		remove(niiname);
}

void niiDelete(const char *niiname) {
	// for niiname "~/d/img" delete img.nii, img.bvec, img.bval, img.json
	niiDeleteFnm(niiname, ".nii");
	niiDeleteFnm(niiname, ".nii.gz");
	niiDeleteFnm(niiname, ".nrrd");
	niiDeleteFnm(niiname, ".nhdr");
	niiDeleteFnm(niiname, ".raw.gz");
	niiDeleteFnm(niiname, ".json");
	niiDeleteFnm(niiname, ".bval");
	niiDeleteFnm(niiname, ".bvec");
}

bool niiExists(const char *pathoutname) {
	char niiname[2048] = {""};
	strcat(niiname, pathoutname);
	strcat(niiname, ".nii");
	if (is_fileexists(niiname))
		return true;
	char gzname[2048] = {""};
	strcat(gzname, pathoutname);
	strcat(gzname, ".nii.gz");
	if (is_fileexists(gzname))
		return true;
	strcpy(niiname, pathoutname);
	strcat(niiname, ".nrrd");
	if (is_fileexists(niiname))
		return true;
	strcpy(niiname, pathoutname);
	strcat(niiname, ".nhdr");
	if (is_fileexists(niiname))
		return true;
	return false;
} // niiExists()

#ifndef W_OK
#define W_OK 2 /* write mode check */
#endif

int strcicmp(char const *a, char const *b) // case insensitive compare
{
	for (;; a++, b++) {
		int d = tolower(*a) - tolower(*b);
		if (d != 0 || !*a)
			return d;
	}
} // strcicmp()

bool isExt(char *file_name, const char *ext) {
	char *p_extension;
	if ((p_extension = strrchr(file_name, '.')) != NULL)
		if (strcicmp(p_extension, ext) == 0)
			return true;
	// if(strcmp(p_extension,ext) == 0) return true;
	return false;
} // isExt()

void cleanISO8859(char *cString) {
	int len = strlen(cString);
	if (len < 1)
		return;
	for (int i = 0; i < len; i++)
		// assume specificCharacterSet (0008,0005) is ISO_IR 100 http://en.wikipedia.org/wiki/ISO/IEC_8859-1
		if (cString[i] < 1) {
			unsigned char c = (unsigned char)cString[i];
			if ((c >= 192) && (c <= 198))
				cString[i] = 'A';
			if (c == 199)
				cString[i] = 'C';
			if ((c >= 200) && (c <= 203))
				cString[i] = 'E';
			if ((c >= 204) && (c <= 207))
				cString[i] = 'I';
			if (c == 208)
				cString[i] = 'D';
			if (c == 209)
				cString[i] = 'N';
			if ((c >= 210) && (c <= 214))
				cString[i] = 'O';
			if (c == 215)
				cString[i] = 'x';
			if (c == 216)
				cString[i] = 'O';
			if ((c >= 217) && (c <= 220))
				cString[i] = 'O';
			if (c == 221)
				cString[i] = 'Y';
			if ((c >= 224) && (c <= 230))
				cString[i] = 'a';
			if (c == 231)
				cString[i] = 'c';
			if ((c >= 232) && (c <= 235))
				cString[i] = 'e';
			if ((c >= 236) && (c <= 239))
				cString[i] = 'i';
			if (c == 240)
				cString[i] = 'o';
			if (c == 241)
				cString[i] = 'n';
			if ((c >= 242) && (c <= 246))
				cString[i] = 'o';
			if (c == 248)
				cString[i] = 'o';
			if ((c >= 249) && (c <= 252))
				cString[i] = 'u';
			if (c == 253)
				cString[i] = 'y';
			if (c == 255)
				cString[i] = 'y';
		}
}

void heudiconvStrPth(char *cString) {
	int len = strlen(cString);
	int j = 0;
	int i = 0;
	bool hasCaret = false;
	while (i < len) {
		if (cString[i] == '^') {
			cString[j++] = kPathSeparator;
			hasCaret = true;
		} else if ((!hasCaret) && (cString[i] == '_')) {
			cString[j++] = kPathSeparator;
		} else if (cString[i] != '-') {
			cString[j] = cString[i];
			j++;
		}
		i++;
	}
	cString[j] = '\0';
}

void heudiconvStr(char *cString) {
	int len = strlen(cString);
	int j = 0;
	int i = 0;
	while (i < len) {
		if (cString[i] != '-') {
			cString[j] = cString[i];
			j++;
		}
		i++;
	}
	cString[j] = '\0';
}

void mkDirs(char *pth) {
	if (strlen(pth) < 1)
		return;
	char newdir[2048] = {""};
	for (size_t pos = 0; pos < strlen(pth); pos++) {
		if (pth[pos] == kPathSeparator) {
			if (!is_dir(newdir, true))
#if defined(_WIN64) || defined(_WIN32)
				mkdir(newdir);
#else
				mkdir(newdir, 0700);
#endif
		}
		char ch[128] = {""};
		snprintf(ch, 128, "%c", pth[pos]);
		strcat(newdir, ch);
	}
	if (!is_dir(newdir, true))
#if defined(_WIN64) || defined(_WIN32)
		mkdir(newdir);
#else
		mkdir(newdir, 0700);
#endif
} // mkDirs()

void createDummyBidsBoilerplate(char *pth, bool isFunc, const char *taskName, const char *acqName) {
	// https://remi-gau.github.io/bids_cookbook/#starters
	char pathSep[2] = {"a"};
	pathSep[0] = kPathSeparator;
	char descfnm[PATH_MAX] = {""};
	char taskfnm[PATH_MAX] = {""};
	char fnm[PATH_MAX] = {""};
	int n = snprintf(fnm, sizeof(fnm), "%s%s", pth, pathSep);
	if (n < 0 || n >= (int)sizeof(fnm))
		return;
	snprintf(taskfnm, sizeof(taskfnm), "%s", fnm);
	snprintf(descfnm, sizeof(descfnm), "%s", fnm);
	snprintf(fnm + strlen(fnm), PATH_MAX - strlen(fnm), "%s", "README.md");
	if (!is_fileexists(fnm)) {
		FILE *fp = fopen(fnm, "w");
		static const char readmePre[] = "Generated using dcm2niix (";
		static const char readmePost[] = ")\n\nDescribe your dataset here. This file was generated by dcm2niix in a single pass. Details like IntendedFor, Subject ID, Session and tasks are not defined.";

		if (fp != NULL) {
			fprintf(fp, "%s", readmePre);
			fprintf(fp, "%s", kDCMdate);
			fprintf(fp, "%s", readmePost);
			fclose(fp);
		}
	}
	snprintf(descfnm + strlen(descfnm), PATH_MAX - strlen(descfnm), "%s", "dataset_description.json");
	if (!is_fileexists(descfnm)) {
		FILE *fp = fopen(descfnm, "w");
		// 1.7.0 introduced B0FieldIdentifier/B0FieldSource, which the
		// reproinx.py post-pass writes; declare a version that supports them.
		static const char readme[] = "{\n    \"Name\": \"dcm2niix dummy dataset\",\n    \"Authors\": [\"Chris Rorden\", \"Alex Teghipco\"],\n    \"BIDSVersion\": \"1.8.0\"\n}\n";
		if (fp != NULL) {
			fprintf(fp, "%s", readme);
			fclose(fp);
		}
	}
	if (!isFunc)
		return; // only functional data gets a task file
	// Pick task/acq from caller (reproin %H supplies both); fall back to the
	// legacy "rest" placeholder when no spec is available (legacy %h path).
	// The reproinx.py post-pass removes generated bare task-X root stubs when
	// _acq- variants for the same task exist, and writes TaskName into the
	// per-series sidecar so bare task runs remain valid.
	const char *taskNm = (taskName != NULL && taskName[0] != '\0') ? taskName : "rest";
	const char *acqNm = (acqName != NULL && acqName[0] != '\0') ? acqName : NULL;
	char taskBase[256];
	if (acqNm != NULL)
		snprintf(taskBase, sizeof(taskBase), "task-%s_acq-%s_bold.json", taskNm, acqNm);
	else
		snprintf(taskBase, sizeof(taskBase), "task-%s_bold.json", taskNm);
	snprintf(taskfnm + strlen(taskfnm), PATH_MAX - strlen(taskfnm), "%s", taskBase);
	if (!is_fileexists(taskfnm)) {
		FILE *fp = fopen(taskfnm, "w");
		if (fp != NULL) {
			if (strcmp(taskNm, "rest") == 0) {
				// Preserve historical CogAtlasID hint for the canonical "rest" task.
				fprintf(fp, "{\n\"TaskName\": \"%s\",\n\"CogAtlasID\": \"https://www.cognitiveatlas.org/task/id/trm_4c8a834779883/\"\n}\n", taskNm);
			} else {
				fprintf(fp, "{\n\"TaskName\": \"%s\"\n}\n", taskNm);
			}
			fclose(fp);
		}
	}
}

int nii_createFilename(struct TDICOMdata dcm, char *niiFilename, struct TDCMopts opts) {
	bool isListOnly = (opts.numSeries < 0) && !opts.isRenameNotConvert; // -n -1 reports this name: never create or delete files (rename mode ignores -n)
	char pth[PATH_MAX] = {""};
	if (strlen(opts.outdir) > 0) {
		strcpy(pth, opts.outdir);
		int w = access(pth, W_OK);
		if (w != 0) {
			// should never happen except with "-b i": see kEXIT_OUTPUT_FOLDER_READ_ONLY for early termination
			//  with "-b i" the code below generates a warning but no files are created
			if (getcwd(pth, sizeof(pth)) != NULL) {
#ifdef USE_CWD_IF_OUTDIR_NO_WRITE // optional: fall back to current working directory
				w = access(pth, W_OK);
				if (w != 0) {
					printError("You do not have write permissions for the directory %s\n", opts.outdir);
					return EXIT_FAILURE;
				}
				printWarning("%s write permission denied. Saving to working directory %s \n", opts.outdir, pth);
#else
				printError("You do not have write permissions for the directory %s\n", opts.outdir);
				return EXIT_FAILURE;
#endif
			}
		}
	}
	char inname[PATH_MAX] = {""}; //{"test%t_%av"}; //% a = acquisition, %n patient name, %t time
	strcpy(inname, opts.filename);
	bool isDcmExt = isExt(inname, ".dcm"); // "%r.dcm" with multi-echo should generate "1.dcm", "1e2.dcm"
	if (isDcmExt) {
		inname[strlen(inname) - 4] = '\0';
	}
	char outname[PATH_MAX] = {""};
	char newstr[PATH_MAX];
	if (strlen(inname) < 1) {
		strcpy(inname, "T%t_N%n_S%s");
	}
	const char kTempPathSeparator = '\a';
	char pathSep[2] = {"a"};
	pathSep[0] = kTempPathSeparator;
	for (size_t pos = 0; pos < strlen(inname); pos++)
		if ((inname[pos] == '\\') || (inname[pos] == '/'))
			inname[pos] = kTempPathSeparator;

	size_t start = 0;
	size_t pos = 0;
	bool isAddNamePostFixes = opts.isAddNamePostFixes;
	bool isCoilReported = false;
	bool isEchoReported = false;
	bool isSeriesReported = false;
	// bool isAcquisitionReported = false;
	bool isImageNumReported = false;
	while (pos < strlen(inname)) {
		if (inname[pos] == '%') {
			if (pos > start) {
				strncpy(&newstr[0], &inname[0] + start, pos - start);
				newstr[pos - start] = '\0';
				strcat(outname, newstr);
			}
			pos++; // extra increment: skip both % and following character
			char f = 'P';
			if (pos < strlen(inname))
				f = toupper(inname[pos]);
			if (f == 'A') {
				isCoilReported = true;
				strcat(outname, dcm.coilName);
			}
			if (f == 'B')
				strcat(outname, dcm.imageBaseName);
			if (f == 'C')
				strcat(outname, dcm.imageComments);
			if (f == 'D')
				strcat(outname, dcm.seriesDescription);
			if (f == 'E') {
				isEchoReported = true;
				snprintf(newstr, PATH_MAX, "%d", dcm.echoNum);
				strcat(outname, newstr);
			}
			if (f == 'F')
				strcat(outname, opts.indirParent);
			if (f == 'G')
				strcat(outname, dcm.accessionNumber);
			if (f == 'H') {
				// nii_createFilename runs once per series; emit the experimental
				// warning only once per process so a 1700-file study does not
				// repeat it for every series.
				static bool warnedHazardousBids = false;
				if (!warnedHazardousBids) {
					printWarning("hazardous (%%h) or reproin (%%H) bids naming experimental\n");
					warnedHazardousBids = true;
				}
				bool isReproin = (inname[pos] == 'H');
				if (isReproin) {
					// One-pass ReproIn emulation. See REPROIN.md and console/reproin.cpp
					// for design notes and known limitations (B0FieldIdentifier,
					// IntendedFor, etc. require a second pass).
					struct TReproinSpec spec;
					bool specOk = reproinParseSpec(&dcm, &spec);
					// Append <study> hierarchy from StudyDescription (or
					// PerformedProcedureStepDescription as fallback). When
					// `-br <name>` is supplied, override that derivation:
					//   -br <name>  -> use <name> as the project subdir
					//   -br ""      -> no project subdir; use -o as BIDS root
					// (-br . is normalised to "" by the CLI parser so callers
					// have a portable way to say "no subdir" on shells that
					// strip empty argv.)
					char studyPth[PATH_MAX] = {""};
					if (opts.isBidsRoot) {
						snprintf(studyPth, sizeof(studyPth), "%s", opts.bidsRoot);
						// Apply the same path-safety scrub as the
						// StudyDescription-derived default so '-br ../escape'
						// or '-br /tmp/other' can't write outside -o.
						reproinSanitizeProjectPath(studyPth);
					} else {
						reproinBuildStudyPath(&dcm, studyPth, sizeof(studyPth));
					}
					if (strlen(studyPth) > 0) {
						if ((strlen(pth) > 0) && (pth[strlen(pth) - 1] != kPathSeparator)) {
							if (strlen(pth) + 1 >= sizeof(pth)) {
								printError("ReproIn output path too long\n");
								return EXIT_FAILURE;
							}
							strcat(pth, kFileSep);
						}
						if (strlen(pth) + strlen(studyPth) >= sizeof(pth)) {
							printError("ReproIn output path too long\n");
							return EXIT_FAILURE;
						}
						strcat(pth, studyPth);
						if (!isListOnly)
							mkDirs(pth);
					}
					if (!isListOnly)
						createDummyBidsBoilerplate(pth, (specOk && strcmp(spec.datatype, "func") == 0),
												   specOk ? spec.task : NULL, specOk ? spec.acq : NULL);
					// Report once per converted series: not per file in rename mode, nor
					// for the -h example name (no SeriesInstanceUID).
					bool isReport = !opts.isRenameNotConvert && dcm.seriesInstanceUID[0] != '\0';
					// -ba y strips SeriesInstanceUID as a source link; keep it out of logs too.
					const char *reportUID = opts.isAnonymizeBIDS ? "(anonymized)" : dcm.seriesInstanceUID;
					if (specOk) {
						isAddNamePostFixes = false;
						if (isReport && spec.hasPrefix)
							printWarning("ReproIn: ignored text before datatype: SeriesNumber=%ld ProtocolName=\"%s\"\n", dcm.seriesNum, dcm.protocolName);
						bool isMultiEcho = dcm.isMultiEcho;
						// Subject: -bi when set (scrubbed below); else heudiconv-style fixup
						// of PatientID. reproinFixupSubjectId scrubs internally.
						char subjectVal[kOptsStr];
						if (strlen(opts.bidsSubject) > 0) {
							snprintf(subjectVal, sizeof(subjectVal), "%s", opts.bidsSubject);
							reproinSanitizeLabel(subjectVal);
						} else {
							reproinFixupSubjectId(dcm.patientID, subjectVal, sizeof(subjectVal));
						}
						// Session: spec _ses- > -bv > omit segment. {date}/DATE resolve to
						// studyDate. reproinResolveSession scrubs internally.
						char sessionVal[kOptsStr];
						reproinResolveSession(&spec, &dcm, opts.bidsSession,
											  sessionVal, sizeof(sessionVal));
						char repName[PATH_MAX];
						bool built = reproinBuildFilename(&spec,
														  subjectVal, sessionVal,
														  dcm.echoNum, isMultiEcho,
														  repName, sizeof(repName));
						if (built) {
							// reproinBuildFilename uses native path separators;
							// convert to the temp separator used by this loop.
							for (size_t i = 0; i < strlen(repName); i++) {
								if (repName[i] == kPathSeparator)
									repName[i] = kTempPathSeparator;
							}
							strcat(outname, repName);
						} else {
							specOk = false;
							if (isReport && subjectVal[0] == '\0')
								printWarning("ReproIn: PatientID has no alphanumerics (use -bi), saved to Unknown/: SeriesNumber=%ld SeriesInstanceUID=%s\n",
											 dcm.seriesNum, reportUID);
						}
					} else if (isReport) // Name the series so the user can fix the protocol (or the DICOMs).
						printWarning("ReproIn: invalid ProtocolName, saved to Unknown/: SeriesNumber=%ld SeriesInstanceUID=%s ProtocolName=\"%s\"\n",
									 dcm.seriesNum, reportUID, dcm.protocolName);
					if (!specOk) {
						// Fallback: legacy "Unknown/<series>_<protocol>" basename.
						strcat(outname, "Unknown");
						snprintf(newstr, PATH_MAX, "%c", kTempPathSeparator);
						strcat(outname, newstr);
						snprintf(newstr, PATH_MAX, "%ld", dcm.seriesNum);
						strcat(outname, newstr);
						strcat(outname, "_");
						strcat(outname, dcm.protocolName);
					}
				} else {
					// Legacy hazardous (%h) path.
					// Subject: -bi when set, else heudiconv-style PatientID
					// fixup, else literal "1" (legacy fallback).
					// Subject/session sanitization: the %H path already filters
					// -bi/-bv through reproinSanitizeLabel; the %h path now does
					// the same so a hostile CLI value can't inject path
					// separators or `..` segments. snprintf bounds the copy so
					// strcat of "sub-"/"ses-" + the scrubbed value can't overflow
					// the local kOptsStr buffer (audit H6).
					char bidsSubject[kOptsStr] = "sub-";
					if (strlen(opts.bidsSubject) > 0) {
						char subjScrub[kOptsStr];
						snprintf(subjScrub, sizeof(subjScrub), "%s", opts.bidsSubject);
						reproinSanitizeLabel(subjScrub);
						if (strlen(subjScrub) > 0 &&
							strlen(bidsSubject) + strlen(subjScrub) < sizeof(bidsSubject))
							strcat(bidsSubject, subjScrub);
						else
							strcat(bidsSubject, "1");
					} else {
						char subjGuess[kOptsStr] = "";
						if (strlen(dcm.patientID) > 0)
							reproinFixupSubjectId(dcm.patientID, subjGuess, sizeof(subjGuess));
						if (strlen(subjGuess) > 0)
							strcat(bidsSubject, subjGuess);
						else
							strcat(bidsSubject, "1");
					}
					// Session: -bv when set, else "YYYYMMDDTHHMMSS" from
					// studyDate+studyTime when both present (studyTime is
					// "HHMMSS.fff", truncate to first 6 chars). 'T' separator
					// matches ISO 8601 compact form and keeps the label
					// alphanumeric — BIDS forbids '-'/'_' in session labels
					// (bids-validator error code 63).
					char bidsSession[kOptsStr] = "ses-";
					if (strlen(opts.bidsSession) > 0) {
						char sessScrub[kOptsStr];
						snprintf(sessScrub, sizeof(sessScrub), "%s", opts.bidsSession);
						reproinSanitizeLabel(sessScrub);
						if (strlen(sessScrub) > 0 &&
							strlen(bidsSession) + strlen(sessScrub) < sizeof(bidsSession))
							strcat(bidsSession, sessScrub);
						else
							strcat(bidsSession, "1");
					} else if (strlen(dcm.studyDate) > 0 && strlen(dcm.studyTime) >= 6) {
						char sessGuess[kOptsStr];
						snprintf(sessGuess, sizeof(sessGuess), "%sT%.6s", dcm.studyDate, dcm.studyTime);
						reproinSanitizeLabel(sessGuess);
						if (strlen(sessGuess) > 0)
							strcat(bidsSession, sessGuess);
						else
							strcat(bidsSession, "1");
					} else {
						strcat(bidsSession, "1");
					}
					if (!isListOnly)
						createDummyBidsBoilerplate(pth, (strstr(dcm.CSA.bidsDataType, "func") != NULL), NULL, NULL);
					if (strlen(dcm.CSA.bidsDataType) < 1) {
						strcat(outname, "Unknown");
						snprintf(newstr, PATH_MAX, "%c", kTempPathSeparator);
						strcat(outname, newstr);
						snprintf(newstr, PATH_MAX, "%ld", dcm.seriesNum);
						strcat(outname, newstr);
						strcat(outname, "_");
						strcat(outname, dcm.protocolName);
					} else {
						isAddNamePostFixes = false;
						strcat(outname, bidsSubject);
						strcat(outname, pathSep);
						strcat(outname, bidsSession);
						strcat(outname, pathSep);
						strcat(outname, dcm.CSA.bidsDataType);
						strcat(outname, pathSep);
						strcat(outname, bidsSubject);
						strcat(outname, "_");
						strcat(outname, bidsSession);
						if (strstr(dcm.CSA.bidsDataType, "func") != NULL) {
							strcat(outname, "_task-");
							if (strlen(dcm.CSA.bidsTask) > 0)
								strcat(outname, dcm.CSA.bidsTask);
							else
								strcat(outname, "rest");
						}
						strcat(outname, dcm.CSA.bidsEntitySuffix);
					}
				}
			}
			if (f == 'I')
				strcat(outname, dcm.patientID);
			if (f == 'J')
				strcat(outname, dcm.seriesInstanceUID);
			if (f == 'K')
				strcat(outname, dcm.studyInstanceUID);
			if (f == 'L') //"L"ocal Institution-generated description or classification of the Procedure Step that was performed.
				strcat(outname, dcm.procedureStepDescription);
			if (f == 'M') {
				if (dcm.manufacturer == kMANUFACTURER_BRUKER)
					strcat(outname, "Br");
				else if (dcm.manufacturer == kMANUFACTURER_GE)
					strcat(outname, "GE");
				else if (dcm.manufacturer == kMANUFACTURER_TOSHIBA)
					strcat(outname, "To");
				else if (dcm.manufacturer == kMANUFACTURER_CANON)
					strcat(outname, "Ca");
				else if (dcm.manufacturer == kMANUFACTURER_UIH)
					strcat(outname, "UI");
				else if (dcm.manufacturer == kMANUFACTURER_PHILIPS)
					strcat(outname, "Ph");
				else if (dcm.manufacturer == kMANUFACTURER_SIEMENS)
					strcat(outname, "Si");
				else if (dcm.manufacturer == kMANUFACTURER_MEDISO)
					strcat(outname, "Me");
				else if (dcm.manufacturer == kMANUFACTURER_MRSOLUTIONS)
					strcat(outname, "MR");
				else if (dcm.manufacturer == kMANUFACTURER_ELEKTA)
					strcat(outname, "El");
				else if (dcm.manufacturer == kMANUFACTURER_VARIAN)
					strcat(outname, "Va");
				else if (dcm.manufacturer == kMANUFACTURER_HOLOGIC)
					strcat(outname, "Ho");
				else if (dcm.manufacturer == kMANUFACTURER_HYPERFINE)
					strcat(outname, "Hy");
				else
					strcat(outname, "NA"); // manufacturer name not available
			}
			if (f == 'N')
				strcat(outname, dcm.patientName);
			if (f == 'O') {
				strcat(outname, dcm.instanceUID);
				if (strlen(dcm.instanceUID) > 0)
					isAddNamePostFixes = false; // should be unique, so no need to post-fix
			}
			if (f == 'P') {
				strcat(outname, dcm.protocolName);
				if (strlen(dcm.protocolName) < 1)
					printWarning("Unable to append protocol name (0018,1030) to filename (it is empty).\n");
			}
			if (f == 'Q')
				strcat(outname, dcm.scanningSequence);
			if (f == 'R') {
				snprintf(newstr, PATH_MAX, "%d", dcm.imageNum);
				strcat(outname, newstr);
				isImageNumReported = true;
			}
			if (f == 'S') {
				snprintf(newstr, PATH_MAX, "%ld", dcm.seriesNum);
				strcat(outname, newstr);
				isSeriesReported = true;
			}
			if (f == 'T') {
				// issue912
				int hh = (int)(dcm.dateTime / 10000);
				int mm = (int)(fmod(dcm.dateTime, 10000) / 100);
				double ss_raw = fmod(dcm.dateTime, 100); // Extract seconds (with fraction)
				// Round seconds
				int ss = (int)round(ss_raw);
				// Ensure seconds are within 0-59 range
				if (ss == 60) {
					ss = 59;
				}
				snprintf(newstr, PATH_MAX, "%02d%02d%02d", hh, mm, ss);
				strcat(outname, newstr);
			}
			if (f == 'U') {
				if (opts.isRenameNotConvert) {
					snprintf(newstr, PATH_MAX, "%d", dcm.acquNum);
					strcat(outname, newstr);
					// isAcquisitionReported = true;
				} else {
					snprintf(newstr, PATH_MAX, "%d", dcm.acquNum);
					strcat(outname, newstr);
#ifdef mySegmentByAcq
					// isAcquisitionReported = true;
#else
					printWarning("'%%u' in output filename can be misleading (issue 526)\n");
#endif
				}
			}
			if (f == 'V') {
				if (dcm.manufacturer == kMANUFACTURER_BRUKER)
					strcat(outname, "Bruker");
				else if (dcm.manufacturer == kMANUFACTURER_CANON)
					strcat(outname, "Canon");
				else if (dcm.manufacturer == kMANUFACTURER_GE)
					strcat(outname, "GE");
				else if (dcm.manufacturer == kMANUFACTURER_ELEKTA)
					strcat(outname, "Elekta");
				else if (dcm.manufacturer == kMANUFACTURER_VARIAN)
					strcat(outname, "Varian");
				else if (dcm.manufacturer == kMANUFACTURER_HOLOGIC)
					strcat(outname, "Hologic");
				else if (dcm.manufacturer == kMANUFACTURER_HYPERFINE)
					strcat(outname, "Hyperfine");
				else if (dcm.manufacturer == kMANUFACTURER_LEICA)
					strcat(outname, "Leica");
				else if (dcm.manufacturer == kMANUFACTURER_MEDISO)
					strcat(outname, "Mediso");
				else if (dcm.manufacturer == kMANUFACTURER_MRSOLUTIONS)
					strcat(outname, "MRsolutions");
				else if (dcm.manufacturer == kMANUFACTURER_PHILIPS)
					strcat(outname, "Philips");
				else if (dcm.manufacturer == kMANUFACTURER_SIEMENS)
					strcat(outname, "Siemens");
				else if (dcm.manufacturer == kMANUFACTURER_TOSHIBA)
					strcat(outname, "Toshiba");
				else if (dcm.manufacturer == kMANUFACTURER_UIH)
					strcat(outname, "UIH");
				else
					strcat(outname, "NA");
			}
			if (f == 'W') { // Weird includes personal data in filename patientWeight
				snprintf(newstr, PATH_MAX, "part%sdob%sg%cwt%d", dcm.bodyPartExamined, dcm.patientBirthDate, dcm.patientSex, (int)round(dcm.patientWeight));
				if (strstr(dcm.institutionName, "Richland"))
					strcat(newstr, "R");
				strcat(outname, newstr);
			}
			if ((f == 'Y') && (dcm.rawDataRunNumber >= 0)) {
				snprintf(newstr, PATH_MAX, "%d", dcm.rawDataRunNumber); // GE (0019,10A2) else (0020,0100)
				strcat(outname, newstr);
			}
			if (f == 'X')
				strcat(outname, dcm.studyID);
			if (f == 'Z')
				strcat(outname, dcm.sequenceName);
			if (f == '@') // StationName (0008,1010)
				strcat(outname, dcm.stationName);
			if (f == '=') // DeviceSerialNumber (0018,1000)
				strcat(outname, dcm.deviceSerialNumber);
			if ((f >= '0') && (f <= '9')) {
				if ((pos < strlen(inname)) && (toupper(inname[pos + 1]) == 'S')) {
					char zeroPad[128] = {""};
					snprintf(zeroPad, 128, "%%0%dd", f - '0');
					snprintf(newstr, PATH_MAX, zeroPad, dcm.seriesNum);
					strcat(outname, newstr);
					pos++; // e.g. %3f requires extra increment: skip both number and following character
				}
				if ((pos < strlen(inname)) && (toupper(inname[pos + 1]) == 'R')) {
					char zeroPad[128] = {""};
					snprintf(zeroPad, 128, "%%0%dd", f - '0');
					snprintf(newstr, PATH_MAX, zeroPad, dcm.imageNum);
					isImageNumReported = true;
					strcat(outname, newstr);
					pos++; // e.g. %3f requires extra increment: skip both number and following character
				}
				if ((pos < strlen(inname)) && (toupper(inname[pos + 1]) == 'Y') && (dcm.rawDataRunNumber >= 0)) {
					char zeroPad[128] = {""};
					snprintf(zeroPad, 128, "%%0%dd", f - '0');
					snprintf(newstr, PATH_MAX, zeroPad, dcm.rawDataRunNumber); // GE (0019,10A2) else (0020,0100)
					strcat(outname, newstr);
					pos++; // e.g. %3f requires extra increment: skip both number and following character
				}
			}
			start = pos + 1;
		} // found a % character
		pos++;
	} // for each character in input
	if (pos > start) { // append any trailing characters
		strncpy(&newstr[0], &inname[0] + start, pos - start);
		newstr[pos - start] = '\0';
		strcat(outname, newstr);
	}
	if ((isAddNamePostFixes) && (!isCoilReported) && (dcm.isCoilVaries)) {
		// snprintf(newstr, PATH_MAX, "_c%d", dcm.coilNum);
		// strcat (outname,newstr);
		strcat(outname, "_c");
		strcat(outname, dcm.coilName);
#ifdef USING_DCM2NIIXFSWRAPPER
		sprintf(mrifsStruct.namePostFixes, "%s_c%s", mrifsStruct.namePostFixes, dcm.coilName);
#endif
	}
	if ((isAddNamePostFixes) && (dcm.numberOfTR > 1) && (dcm.TR > 0)) {
		snprintf(newstr, PATH_MAX, "_r%g", dcm.TR);
		strcat(outname, newstr);
	}
// myMultiEchoFilenameSkipEcho1 https://github.com/rordenlab/dcm2niix/issues/237
#ifdef myMultiEchoFilenameSkipEcho1
	if ((isAddNamePostFixes) && (!isEchoReported) && (dcm.isMultiEcho)) { // multiple echoes saved as same series
#else
	if ((isAddNamePostFixes) && (!isEchoReported) && ((dcm.isMultiEcho) || (dcm.echoNum > 1))) { // multiple echoes saved as same series
#endif
		if ((dcm.echoNum < 1) && (dcm.TE > 0))
			snprintf(newstr, PATH_MAX, "_e%g", dcm.TE); // issue568: Siemens XA20 might omit echo number
		else
			snprintf(newstr, PATH_MAX, "_e%d", dcm.echoNum);
		strcat(outname, newstr);
		isEchoReported = true;
#ifdef USING_DCM2NIIXFSWRAPPER
		sprintf(mrifsStruct.namePostFixes, "%s%s", mrifsStruct.namePostFixes, newstr);
#endif
	}
	if ((isAddNamePostFixes) && (!isSeriesReported) && (!isEchoReported) && (dcm.echoNum > 1)) { // last resort: user provided no method to disambiguate echo number in filename
		snprintf(newstr, PATH_MAX, "_e%d", dcm.echoNum);
		strcat(outname, newstr);
		isEchoReported = true;
#ifdef USING_DCM2NIIXFSWRAPPER
		sprintf(mrifsStruct.namePostFixes, "%s%s", mrifsStruct.namePostFixes, newstr);
#endif
	}
	if ((dcm.isNonParallelSlices) && (!isImageNumReported)) {
		snprintf(newstr, PATH_MAX, "_i%05d", dcm.imageNum);
		strcat(outname, newstr);
#ifdef USING_DCM2NIIXFSWRAPPER
		sprintf(mrifsStruct.namePostFixes, "%s%s", mrifsStruct.namePostFixes, newstr);
#endif
	}
	/*if (dcm.maxGradDynVol > 0) { //Philips segmented
	snprintf(newstr, PATH_MAX, "_v%04d", dcm.gradDynVol+1); //+1 as indexed from zero
	strcat (outname,newstr);
	}*/
	if ((isAddNamePostFixes) && (dcm.isNoRF)) {
		strcat(outname, "_noRF"); // RF-off (noise) volumes split from their imaging series
#ifdef USING_DCM2NIIXFSWRAPPER
		sprintf(mrifsStruct.namePostFixes, "%s_noRF", mrifsStruct.namePostFixes);
#endif
	}
	if ((isAddNamePostFixes) && (dcm.isHasImaginary)) {
		strcat(outname, "_imaginary"); // has phase map
#ifdef USING_DCM2NIIXFSWRAPPER
		sprintf(mrifsStruct.namePostFixes, "%s_imaginary", mrifsStruct.namePostFixes);
#endif
	}
	if ((isAddNamePostFixes) && (dcm.isHasReal) && (dcm.isRealIsPhaseMapHz)) {
		strcat(outname, "_fieldmaphz"); // has field map
#ifdef USING_DCM2NIIXFSWRAPPER
		sprintf(mrifsStruct.namePostFixes, "%s_fieldmaphz", mrifsStruct.namePostFixes);
#endif
	}
	if ((isAddNamePostFixes) && (dcm.isHasReal) && (!dcm.isRealIsPhaseMapHz)) {
		strcat(outname, "_real"); // has phase map
#ifdef USING_DCM2NIIXFSWRAPPER
		sprintf(mrifsStruct.namePostFixes, "%s_real", mrifsStruct.namePostFixes);
#endif
	}
	if ((isAddNamePostFixes) && (dcm.isHasPhase)) {
		strcat(outname, "_ph"); // has phase map
		if (dcm.isHasMagnitude)
			strcat(outname, "Mag"); // Philips enhanced with BOTH phase and Magnitude in single file
#ifdef USING_DCM2NIIXFSWRAPPER
		sprintf(mrifsStruct.namePostFixes, "%s_ph", mrifsStruct.namePostFixes);
#endif
	}
	if ((isAddNamePostFixes) && (dcm.dixonType != kDIXON_NONE)) {
		const char *dixonPostFix[] = {"", "_water", "_fat", "_inphase", "_outphase"}; // kDIXON_* order
		strcat(outname, dixonPostFix[dcm.dixonType]);
#ifdef USING_DCM2NIIXFSWRAPPER
		strcat(mrifsStruct.namePostFixes, dixonPostFix[dcm.dixonType]);
#endif
	}
	if ((isAddNamePostFixes) && (dcm.pmLabel[0])) { // issue 1041
		strcat(outname, "_");
		strcat(outname, dcm.pmLabel);
#ifdef USING_DCM2NIIXFSWRAPPER
		strcat(mrifsStruct.namePostFixes, "_");
		strcat(mrifsStruct.namePostFixes, dcm.pmLabel);
#endif
	}
	if ((isAddNamePostFixes) && (dcm.aslFlags == kASL_FLAG_NONE) && (dcm.triggerDelayTime >= 1) && (dcm.manufacturer != kMANUFACTURER_GE)) { // issue 336 GE uses this for slice timing
		snprintf(newstr, PATH_MAX, "_t%d", (int)roundf(dcm.triggerDelayTime));
		strcat(outname, newstr);
#ifdef USING_DCM2NIIXFSWRAPPER
		sprintf(mrifsStruct.namePostFixes, "%s%s", mrifsStruct.namePostFixes, newstr);
#endif
	}
	// could add (isAddNamePostFixes) to these next two, but consequences could be catastrophic
	if (dcm.isRawDataStorage) // avoid name clash for Philips XX_ files
		strcat(outname, "_Raw");
	if (dcm.isGrayscaleSoftcopyPresentationState) // avoid name clash for Philips PS_ files
		strcat(outname, "_PS");
	if (isDcmExt)
		strcat(outname, ".dcm");
	if (strlen(outname) < 1)
		strcpy(outname, "dcm2nii_invalidName");
	if (outname[0] == '.')
		outname[0] = '_'; // make sure not a hidden file
// eliminate illegal characters http://msdn.microsoft.com/en-us/library/windows/desktop/aa365247(v=vs.85).aspx
//  https://github.com/rordenlab/dcm2niix/issues/237
#ifdef myOsSpecificFilenameMask
#define kMASK_WINDOWS_SPECIAL_CHARACTERS 0
#else
#define kMASK_WINDOWS_SPECIAL_CHARACTERS 1
#endif
#if defined(_WIN64) || defined(_WIN32) || defined(kMASK_WINDOWS_SPECIAL_CHARACTERS) // https://stackoverflow.com/questions/1976007/what-characters-are-forbidden-in-windows-and-linux-directory-names
	for (size_t pos = 0; pos < strlen(outname); pos++)
		if ((outname[pos] == '\\') || (outname[pos] == '/') || (outname[pos] == ' ') || (outname[pos] == '<') || (outname[pos] == '>') || (outname[pos] == ':') || (outname[pos] == ';') || (outname[pos] == '"') // || (outname[pos] == '/') || (outname[pos] == '\\')
																																																				  //|| (outname[pos] == '^') issue398
			|| (outname[pos] == '$')																																											  // issue749
			|| (outname[pos] == '*') || (outname[pos] == '|') || (outname[pos] == '?'))
			outname[pos] = '_';
#else
	for (size_t pos = 0; pos < strlen(outname); pos++)
		if (outname[pos] == ':') // not allowed by MacOS
			outname[pos] = '_';
#endif
#if !defined(_WIN64) || !defined(_WIN32)
	for (size_t pos = 0; pos < strlen(outname); pos++)
		if (outname[pos] == '`' || outname[pos] == '$') // unix shell expansion characters
			outname[pos] = '_';
#endif
	cleanISO8859(outname);
	// re-insert explicit path separators: -f %t/%s_%p will have folder for time, but will not segment a protocol named "fMRI\bold"
	for (int pos = 0; pos < (int)strlen(outname); pos++) {
		if (outname[pos] == kTempPathSeparator)
			outname[pos] = kPathSeparator; // e.g. for Windows, convert "/" to "\"
		if (outname[pos] < 32)			   // https://en.wikipedia.org/wiki/ASCII#Control_characters
			outname[pos] = '_';
	}
	char baseoutname[2048] = {""};
	strcat(baseoutname, pth);
	char appendChar[2] = {"a"};
	appendChar[0] = kPathSeparator;
	if ((strlen(pth) > 0) && (pth[strlen(pth) - 1] != kPathSeparator) && (outname[0] != kPathSeparator))
		strcat(baseoutname, appendChar);
	// remove redundant underscores
	int len = strlen(outname);
	int outpos = 0;
	for (int inpos = 0; inpos < len; inpos++) {
		if ((outpos > 0) && (outname[inpos] == '_') && (outname[outpos - 1] == '_'))
			continue;
		outname[outpos] = outname[inpos];
		outpos++;
	}
	outname[outpos] = 0;
	// Allow user to specify new folders, e.g. "-f dir/%p" or "-f %s/%p/%m"
	//  These folders are created if they do not exist
	char *sep = strchr(outname, kPathSeparator);
#if defined(USING_R) && (defined(_WIN64) || defined(_WIN32))
	// R also uses forward slash on Windows, so allow it here
	if (!sep)
		sep = strchr(outname, '/');
#endif
	if (sep) {
		char newdir[2048] = {""};
		strcat(newdir, baseoutname);
		// struct stat st = {0};
		for (size_t pos = 0; pos < strlen(outname); pos++) {
			if (outname[pos] == kPathSeparator) {
				// if (stat(newdir, &st) == -1)
				if (!isListOnly && !is_dir(newdir, true))
#if defined(_WIN64) || defined(_WIN32)
					mkdir(newdir);
#else
					mkdir(newdir, 0700);
#endif
			}
			char ch[128] = {""};
			snprintf(ch, 128, "%c", outname[pos]);
			strcat(newdir, ch);
		}
	}
	// printMessage("path='%s' name='%s'\n", pathoutname, outname);
	// make sure outname is unique
	strcat(baseoutname, outname);
	char pathoutname[2048] = {""};
	strcat(pathoutname, baseoutname);
	if (opts.isRenameNotConvert || (opts.nameConflictBehavior == kNAME_CONFLICT_NONE)) { // NIfTI names do not apply: copyFile byte-compares existing targets
		strcpy(niiFilename, pathoutname);
		return EXIT_SUCCESS;
	}
	if (isListOnly && (opts.nameConflictBehavior != kNAME_CONFLICT_ADD_SUFFIX)) { // -w 0/1: the name a conversion would use or skip
		strcpy(niiFilename, pathoutname);
		return EXIT_SUCCESS;
	}
	if ((niiExists(pathoutname)) && (opts.nameConflictBehavior == kNAME_CONFLICT_SKIP)) {
		printWarning("Skipping existing file named %s\n", pathoutname);
		return EXIT_FAILURE;
	}
	if ((niiExists(pathoutname)) && (opts.nameConflictBehavior == kNAME_CONFLICT_OVERWRITE)) {
		printWarning("Overwriting existing file with the name %s\n", pathoutname);
		if (!opts.isOnlyBIDS) // -b o writes no image, so must not delete one
			niiDelete(pathoutname);
		strcpy(niiFilename, pathoutname);
		return EXIT_SUCCESS;
	}
	int i = 0;
	while (niiExists(pathoutname) && (i < 26)) {
		strcpy(pathoutname, baseoutname);
		appendChar[0] = 'a' + i;
		strcat(pathoutname, appendChar);
		i++;
	}
	if (i >= 26) {
		printError("Too many NIFTI images with the name %s\n", baseoutname);
		return EXIT_FAILURE;
	}
	// printMessage("-->%s\n",pathoutname); return EXIT_SUCCESS;
	// printMessage("outname=%s\n", pathoutname);
	strcpy(niiFilename, pathoutname);
	return EXIT_SUCCESS;
} // nii_createFilename()

void nii_createDummyFilename(char *niiFilename, struct TDCMopts opts) {
	// generate string that illustrating sample of filename
	struct TDICOMdata d = clear_dicom_data();
	strcpy(d.patientName, "John_Doe");
	strcpy(d.patientID, "ID123");
	strcpy(d.accessionNumber, "ID123");
	strcpy(d.imageType, "ORIGINAL");
	strcpy(d.imageComments, "imgComments");
	strcpy(d.studyDate, "1/1/1977");
	strcpy(d.studyTime, "11:11:11");
	strcpy(d.protocolName, "MPRAGE");
	strcpy(d.seriesDescription, "T1_mprage");
	strcpy(d.sequenceName, "T1");
	strcpy(d.scanningSequence, "tfl3d1_ns");
	strcpy(d.sequenceVariant, "tfl3d1_ns");
	strcpy(d.manufacturersModelName, "N/A");
	strcpy(d.procedureStepDescription, "");
	strcpy(d.seriesInstanceUID, "");
	strcpy(d.studyInstanceUID, "");
	strcpy(d.bodyPartExamined, "");
	strcpy(opts.indirParent, "myFolder");
	opts.numSeries = -1; // list only: an example name must not create folders or delete files
	opts.isRenameNotConvert = false;
	char niiFilenameBase[PATH_MAX] = {"/usr/myFolder/dicom.dcm"};
	nii_createFilename(d, niiFilenameBase, opts);
	strcpy(niiFilename, "Example output filename: '");
	strcat(niiFilename, niiFilenameBase);
	if (opts.saveFormat == kSaveFormatMGH) {
		if (opts.isGz)
			strcat(niiFilename, ".mgz'");
		else
			strcat(niiFilename, ".mgh'");
	} else if (opts.saveFormat == kSaveFormatNRRD) {
		if (opts.isGz)
			strcat(niiFilename, ".nhdr'");
		else
			strcat(niiFilename, ".nrrd'");
#ifdef myEnableJNIFTI
	} else if (opts.saveFormat == kSaveFormatJNII) {
		strcat(niiFilename, ".jnii'");
	} else if (opts.saveFormat == kSaveFormatBNII) {
		strcat(niiFilename, ".bnii'");
#endif
	} else {
		if (opts.isZStd)
			strcat(niiFilename, ".nii.zst'");
		else if (opts.isGz)
			strcat(niiFilename, ".nii.gz'");
		else
			strcat(niiFilename, ".nii'");
	}
} // nii_createDummyFilename()

#ifndef myDisableZLib

#ifndef MiniZ
unsigned long mz_compressBound(unsigned long source_len) {
	return compressBound(source_len);
}

unsigned long mz_crc32(unsigned long crc, const unsigned char *ptr, size_t buf_len) {
	return crc32(crc, ptr, (uInt)buf_len);
}
#endif

#ifndef MZ_UBER_COMPRESSION // defined in miniz, not defined in zlib
#define MZ_UBER_COMPRESSION 9
#endif

#ifndef MZ_DEFAULT_LEVEL
#define MZ_DEFAULT_LEVEL 6
#endif

// Returns EXIT_SUCCESS / EXIT_FAILURE. NEVER frees src_buffer — the caller owns
// it (callers pass either the outer image buffer or a locally-owned buffer they
// free themselves); freeing here previously leaked on success and risked a
// double-free of the caller's image on failure.
int writeNiiGz(char *baseName, struct nifti_1_header hdr, unsigned char *src_buffer, unsigned long src_len, int gzLevel, bool isSkipHeader) {
	// create gz file in RAM, save to disk http://www.zlib.net/zlib_how.html
	//  in general this single-threaded approach is slower than PIGZ but is useful for slow (network attached) disk drives
	char fname[2048] = {""};
	strcpy(fname, baseName);
	if (!isSkipHeader)
		strcat(fname, ".nii.gz");
	unsigned long hdrPadBytes = sizeof(hdr) + 4; // 348 byte header + 4 byte pad
	if (isSkipHeader)
		hdrPadBytes = 0;
	unsigned long cmp_len = mz_compressBound(src_len + hdrPadBytes);
	if (cmp_len > (unsigned long)UINT_MAX) // avail_out is a 32-bit uInt; a bound that exceeds it would wrap and corrupt the stream
		return EXIT_FAILURE;
	unsigned char *pCmp = (unsigned char *)malloc(cmp_len);
	if (pCmp == NULL)
		return EXIT_FAILURE;
	z_stream strm;
	strm.total_in = 0;
	strm.total_out = 0;
	strm.zalloc = Z_NULL;
	strm.zfree = Z_NULL;
	strm.opaque = Z_NULL;
	strm.next_out = pCmp;					// output char array
	strm.avail_out = (unsigned int)cmp_len; // size of output
	int zLevel = MZ_DEFAULT_LEVEL;			// Z_DEFAULT_COMPRESSION;
	if ((gzLevel > 0) && (gzLevel < 11))
		zLevel = gzLevel;
	if (zLevel > MZ_UBER_COMPRESSION)
		zLevel = MZ_UBER_COMPRESSION;
	if (deflateInit(&strm, zLevel) != Z_OK) {
		free(pCmp);
		return EXIT_FAILURE;
	}
	unsigned char *pHdr = NULL;
	if (!isSkipHeader) {
		// add header
		pHdr = (unsigned char *)malloc(hdrPadBytes);
		if (pHdr == NULL) {
			deflateEnd(&strm);
			free(pCmp);
			return EXIT_FAILURE;
		}
		pHdr[hdrPadBytes - 1] = 0;
		pHdr[hdrPadBytes - 2] = 0;
		pHdr[hdrPadBytes - 3] = 0;
		pHdr[hdrPadBytes - 4] = 0;
		memcpy(pHdr, &hdr, sizeof(hdr));
		strm.avail_in = (unsigned int)hdrPadBytes; // size of input
		strm.next_in = (uint8_t *)pHdr;			   // input header -- TPX strm.next_in = (Bytef *)pHdr; uint32_t
		deflate(&strm, Z_NO_FLUSH);
	}
	// add image
	strm.avail_in = (unsigned int)src_len; // size of input
	strm.next_in = (uint8_t *)src_buffer;  // input image -- TPX strm.next_in = (Bytef *)src_buffer;
	int zret = deflate(&strm, Z_FINISH);   // Z_NO_FLUSH;
	// finish up
	deflateEnd(&strm);
	if (zret != Z_STREAM_END) { // the compressBound + UINT_MAX guard should prevent Z_BUF_ERROR; fail closed if not
		free(pCmp);
		if (!isSkipHeader)
			free(pHdr);
		return EXIT_FAILURE;
	}
	unsigned long file_crc32 = mz_crc32(0L, Z_NULL, 0);
	if (!isSkipHeader)
		file_crc32 = mz_crc32(file_crc32, pHdr, (unsigned int)hdrPadBytes);
	file_crc32 = mz_crc32(file_crc32, src_buffer, (unsigned int)src_len);
	cmp_len = strm.total_out;
	if (cmp_len <= 0) {
		free(pCmp);
		if (!isSkipHeader)
			free(pHdr);
		return EXIT_FAILURE;
	}
	FILE *fileGz = fopen(fname, "wb");
	if (!fileGz) {
		free(pCmp);
		if (!isSkipHeader)
			free(pHdr);
		return EXIT_FAILURE;
	}
	// write header http://www.gzip.org/zlib/rfc-gzip.html
	fputc((char)0x1f, fileGz); // ID1
	fputc((char)0x8b, fileGz); // ID2
	fputc((char)0x08, fileGz); // CM - use deflate compression method
	fputc((char)0x00, fileGz); // FLG - no addition fields
	fputc((char)0x00, fileGz); // MTIME0
	fputc((char)0x00, fileGz); // MTIME1
	fputc((char)0x00, fileGz); // MTIME2
	fputc((char)0x00, fileGz); // MTIME2
	fputc((char)0x00, fileGz); // XFL
	fputc((char)0xff, fileGz); // OS
	// write Z-compressed data
	size_t nWrit = fwrite(&pCmp[2], sizeof(char), cmp_len - 6, fileGz); //-6 as LZ78 format has 2 bytes header (typically 0x789C) and 4 bytes tail (ADLER 32)
	// write tail: write redundancy check and uncompressed size as bytes to ensure LITTLE-ENDIAN order
	fputc((unsigned char)(file_crc32), fileGz);
	fputc((unsigned char)(file_crc32 >> 8), fileGz);
	fputc((unsigned char)(file_crc32 >> 16), fileGz);
	fputc((unsigned char)(file_crc32 >> 24), fileGz);
	fputc((unsigned char)(strm.total_in), fileGz);
	fputc((unsigned char)(strm.total_in >> 8), fileGz);
	fputc((unsigned char)(strm.total_in >> 16), fileGz);
	fputc((unsigned char)(strm.total_in >> 24), fileGz);
	// fail closed on a short write or a flush/close error (e.g. disk full), so a
	// caller does not emit a sidecar next to a truncated .nii.gz. ferror() covers
	// every fputc/fwrite to the stream (header magic + trailer), mechanically
	// completing the write contract without checking each fputc individually.
	int streamErr = ferror(fileGz);
	int closeErr = (fclose(fileGz) != 0);
	free(pCmp);
	if (!isSkipHeader)
		free(pHdr);
	if ((nWrit != (size_t)(cmp_len - 6)) || streamErr || closeErr) {
		remove(fname); // do not leave a truncated .nii.gz that looks valid
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
} // writeNiiGz()
#endif

#ifndef USING_R

int pigz_File(char *fname, struct TDCMopts opts, size_t imgsz) {
	// given "/dir/file.nii" creates "/dir/file.nii.gz"
	char blockSize[768];
	strcpy(blockSize, "");
	//-b 960 increases block size from 128 to 960: each block has 32kb lead in... so less redundancy
	if (imgsz > 1000000)
		strcpy(blockSize, " -b 960");
	char command[768];
	strcpy(command, "\"");
	strcat(command, opts.pigzname);
	if ((opts.gzLevel > 0) && (opts.gzLevel < 12)) {
		char newstr[256];
		snprintf(newstr, sizeof(newstr), "\"%.*s --no-time -n -f -%d \"", 200, blockSize, opts.gzLevel);
		// snprintf(newstr, 256, "\"%s -n -f -%d \"", blockSize, opts.gzLevel);
		// 749 snprintf(newstr, 256, "\"%s -n -f -%d '", blockSize, opts.gzLevel);
		strcat(command, newstr);
	} else {
		char newstr[256];
		snprintf(newstr, 256, "\"%.*s --no-time -n \"", 200, blockSize);
		// 749 snprintf(newstr, 256, "\"%s -n '", blockSize);
		strcat(command, newstr);
	}
	strcat(command, fname);
	// issue749 use single quote to prevent expansion of $
	// 749 strcat(command, "'"); //add quotes in case spaces in filename 'pigz "c:\my dir\img.nii"'
	strcat(command, "\"");			   // add quotes in case spaces in filename 'pigz "c:\my dir\img.nii"'
#if defined(_WIN64) || defined(_WIN32) // using CreateProcess instead of system to run in background (avoids screen flicker)
	DWORD exitCode;
	PROCESS_INFORMATION ProcessInfo = {0};
	STARTUPINFO startupInfo = {0};
	startupInfo.cb = sizeof(startupInfo);
	// StartupInfo.cb = sizeof StartupInfo ; //Only compulsory field
	bool compressFailed = false;
	if (CreateProcess(NULL, command, NULL, NULL, FALSE, NORMAL_PRIORITY_CLASS | CREATE_NO_WINDOW, NULL, NULL, &startupInfo, &ProcessInfo)) {
		// printMessage("compression --- %s\n",command);
		WaitForSingleObject(ProcessInfo.hProcess, INFINITE);
		// fail closed when pigz starts but exits nonzero (e.g. disk full)
		if (!GetExitCodeProcess(ProcessInfo.hProcess, &exitCode) || (exitCode != 0))
			compressFailed = true;
		CloseHandle(ProcessInfo.hThread);
		CloseHandle(ProcessInfo.hProcess);
	} else {
		printMessage("Compression failed %s\n", command);
		compressFailed = true;
	}
#else  // if win else linux
	int ret = system(command);
	bool compressFailed = (ret != 0); // nonzero shell/pigz status = compression did not succeed
	if (ret == -1)
		printWarning("Failed to execute: %s\n", command);
#endif // else linux
	if (opts.isVerbose > 1)
		printMessage("Compress: %s\n", command);
	if (compressFailed) {
		// fail closed: the requested .gz is missing/corrupt, so the caller must
		// not report success (and emit a sidecar) for it.
		printError("External compression failed: %s\n", command);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
} // pigz_File()

#define kMGHpad 97

#ifdef __GNUC__
#define PACKD(...) __VA_ARGS__ __attribute__((__packed__))
#else
#define PACKD(...) __pragma(pack(push, 1)) __VA_ARGS__ __pragma(pack(pop))
#endif

PACKD(typedef struct {
	int32_t version, width, height, depth, nframes, type, dof;
	int16_t goodRASFlag;
	float spacingX, spacingY, spacingZ, xr, xa, xs, yr, ya, ys, zr, za, zs, cr, ca, cs;
	int16_t pad[kMGHpad];
})
Tmgh;

PACKD(typedef struct {
	float TR, FlipAngle, TE, TI;
})
TmghFooter;

// Returns EXIT_SUCCESS / EXIT_FAILURE. NEVER frees src_buffer (caller owns it).
// Hardened to the same contract as writeNiiGz() (audit: legacy MGZ writer).
int writeMghGz(char *baseName, Tmgh hdr, TmghFooter footer, unsigned char *src_buffer, unsigned long src_len, int gzLevel) {
	// create gz file in RAM, save to disk http://www.zlib.net/zlib_how.html
	//  in general this single-threaded approach is slower than PIGZ but is useful for slow (network attached) disk drives
	char fname[2048] = {""};
	strcpy(fname, baseName);
	unsigned long hdrPadBytes = sizeof(hdr);
	// Bound over EVERY byte fed to deflate: header + image + footer. (Sizing
	// without the footer can under-allocate the output for worst-case input.)
	unsigned long cmp_len = mz_compressBound(src_len + hdrPadBytes + sizeof(footer));
	if (cmp_len > (unsigned long)UINT_MAX) // avail_out is a 32-bit uInt; refuse a bound that would wrap
		return EXIT_FAILURE;
	unsigned char *pCmp = (unsigned char *)malloc(cmp_len);
	if (pCmp == NULL)
		return EXIT_FAILURE;
	z_stream strm;
	strm.total_in = 0;
	strm.total_out = 0;
	strm.zalloc = Z_NULL;
	strm.zfree = Z_NULL;
	strm.opaque = Z_NULL;
	strm.next_out = pCmp;					// output char array
	strm.avail_out = (unsigned int)cmp_len; // size of output
	int zLevel = MZ_DEFAULT_LEVEL;			// Z_DEFAULT_COMPRESSION;
	if ((gzLevel > 0) && (gzLevel < 11))
		zLevel = gzLevel;
	if (zLevel > MZ_UBER_COMPRESSION)
		zLevel = MZ_UBER_COMPRESSION;
	if (deflateInit(&strm, zLevel) != Z_OK) {
		free(pCmp);
		return EXIT_FAILURE;
	}
	// Z_FINISH must be on the LAST chunk (the footer). The previous code finished
	// the stream on the image and then tried to deflate the footer with
	// Z_NO_FLUSH (a no-op after Z_FINISH), so the footer was omitted from the
	// stream while the gzip CRC/ISIZE still counted it -> every .mgz failed the
	// decompressor's CRC check. (audit: legacy MGZ writer was producing corrupt output.)
	// add header
	strm.avail_in = (unsigned int)sizeof(hdr); // size of input
	strm.next_in = (uint8_t *)&hdr.version;
	int zret = deflate(&strm, Z_NO_FLUSH);
	// add image
	strm.avail_in = (unsigned int)src_len; // size of input
	strm.next_in = (uint8_t *)src_buffer;  // input image -- TPX strm.next_in = (Bytef *)src_buffer;
	if (zret == Z_OK)
		zret = deflate(&strm, Z_NO_FLUSH);
	// add footer (last chunk -> Z_FINISH finalises the deflate stream)
	strm.avail_in = (unsigned int)sizeof(footer); // size of input
	strm.next_in = (uint8_t *)&footer.TR;
	if (zret == Z_OK)
		zret = deflate(&strm, Z_FINISH);
	// finish up
	deflateEnd(&strm);
	if (zret != Z_STREAM_END) { // the bound should prevent Z_BUF_ERROR; fail closed if not
		free(pCmp);
		return EXIT_FAILURE;
	}
	unsigned long file_crc32 = mz_crc32(0L, Z_NULL, 0);
	file_crc32 = mz_crc32(file_crc32, (uint8_t *)&hdr.version, (unsigned int)sizeof(hdr));
	file_crc32 = mz_crc32(file_crc32, src_buffer, (unsigned int)src_len);
	file_crc32 = mz_crc32(file_crc32, (uint8_t *)&footer.TR, (unsigned int)sizeof(footer));
	cmp_len = strm.total_out;
	if (cmp_len <= 0) {
		free(pCmp);
		return EXIT_FAILURE;
	}
	FILE *fileGz = fopen(fname, "wb");
	if (!fileGz) {
		free(pCmp);
		return EXIT_FAILURE;
	}
	// write header http://www.gzip.org/zlib/rfc-gzip.html
	fputc((char)0x1f, fileGz); // ID1
	fputc((char)0x8b, fileGz); // ID2
	fputc((char)0x08, fileGz); // CM - use deflate compression method
	fputc((char)0x00, fileGz); // FLG - no addition fields
	fputc((char)0x00, fileGz); // MTIME0
	fputc((char)0x00, fileGz); // MTIME1
	fputc((char)0x00, fileGz); // MTIME2
	fputc((char)0x00, fileGz); // MTIME2
	fputc((char)0x00, fileGz); // XFL
	fputc((char)0xff, fileGz); // OS
	// write Z-compressed data
	size_t nWrit = fwrite(&pCmp[2], sizeof(char), cmp_len - 6, fileGz); //-6 as LZ78 format has 2 bytes header (typically 0x789C) and 4 bytes tail (ADLER 32)
	// write tail: write redundancy check and uncompressed size as bytes to ensure LITTLE-ENDIAN order
	fputc((unsigned char)(file_crc32), fileGz);
	fputc((unsigned char)(file_crc32 >> 8), fileGz);
	fputc((unsigned char)(file_crc32 >> 16), fileGz);
	fputc((unsigned char)(file_crc32 >> 24), fileGz);
	fputc((unsigned char)(strm.total_in), fileGz);
	fputc((unsigned char)(strm.total_in >> 8), fileGz);
	fputc((unsigned char)(strm.total_in >> 16), fileGz);
	fputc((unsigned char)(strm.total_in >> 24), fileGz);
	// fail closed on a short write / stream / close error (ferror covers the
	// fputc magic + trailer); remove the truncated .mgz so it can't look valid.
	int streamErr = ferror(fileGz);
	int closeErr = (fclose(fileGz) != 0);
	free(pCmp);
	if ((nWrit != (size_t)(cmp_len - 6)) || streamErr || closeErr) {
		remove(fname);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
} // writeMghGz()

int nii_saveMGH(char *niiFilename, struct nifti_1_header hdr, unsigned char *im, struct TDCMopts opts, struct TDICOMdata d, struct TDTI4D *dti4D, int numDTI) {
	// FreeSurfer does not use a permissive license, so we must reverse engineer code
	// https://surfer.nmr.mgh.harvard.edu/fswiki/FsTutorial/MghFormat
	int nDim = hdr.dim[0];
	// printMessage("NRRD writer is experimental\n");
	if (nDim < 1)
		return EXIT_FAILURE;
	bool isGz = opts.isGz;
	size_t imgsz = nii_ImgBytes(hdr);
	if ((isGz) && (imgsz >= 2147483647)) {
		printWarning("Saving huge image uncompressed (many GZip tools have 2 Gb limit).\n");
		isGz = false;
	}
	// fill the footer
	TmghFooter footer;
	footer.TR = d.TR;
	footer.FlipAngle = d.flipAngle;
	footer.TE = d.TE;
	footer.TI = d.TI;
#ifdef __LITTLE_ENDIAN__ // mgh data ALWAYS big endian!
	nifti_swap_4bytes(4, &footer.TR);
#endif
	// fill the header
	Tmgh mgh;
	mgh.version = 1;
	mgh.width = hdr.dim[1];
	mgh.height = hdr.dim[2];
	mgh.depth = hdr.dim[3];
	mgh.nframes = max(hdr.dim[4], 1);
	if (hdr.datatype == DT_UINT8)
		mgh.type = 0;
	else if (hdr.datatype == DT_INT16)
		mgh.type = 4;
	else if (hdr.datatype == DT_INT32)
		mgh.type = 1;
	else if (hdr.datatype == DT_FLOAT32)
		mgh.type = 3;
	else {
		printError("MGH format does not support NIfTI datatype %d\n", hdr.datatype);
		return EXIT_FAILURE;
	}
	mgh.dof = 0;
	mgh.goodRASFlag = !d.isUncalibratedTomo;
	float xmm = hdr.pixdim[1];
	float ymm = hdr.pixdim[2];
	float zmm = hdr.pixdim[3];
	// avoid divide by zero errors:
	if (xmm <= 0.0)
		xmm = 1.0;
	if (ymm <= 0.0)
		ymm = 1.0;
	if (zmm <= 0.0)
		zmm = 1.0;
	mgh.spacingX = xmm;
	mgh.spacingY = ymm;
	mgh.spacingZ = zmm;
	mgh.xr = hdr.srow_x[0] / xmm;
	mgh.xa = hdr.srow_y[0] / xmm;
	mgh.xs = hdr.srow_z[0] / xmm;
	mgh.yr = hdr.srow_x[1] / ymm;
	mgh.ya = hdr.srow_y[1] / ymm;
	mgh.ys = hdr.srow_z[1] / ymm;
	mgh.zr = hdr.srow_x[2] / zmm;
	mgh.za = hdr.srow_y[2] / zmm;
	mgh.zs = hdr.srow_z[2] / zmm;
	float vec[3];
	vec[0] = hdr.dim[1] * 0.5;
	vec[1] = hdr.dim[2] * 0.5;
	vec[2] = hdr.dim[3] * 0.5;
	mgh.cr = hdr.srow_x[0] * vec[0] + hdr.srow_x[1] * vec[1] + hdr.srow_x[2] * vec[2] + hdr.srow_x[3];
	mgh.ca = hdr.srow_y[0] * vec[0] + hdr.srow_y[1] * vec[1] + hdr.srow_y[2] * vec[2] + hdr.srow_y[3];
	mgh.cs = hdr.srow_z[0] * vec[0] + hdr.srow_z[1] * vec[1] + hdr.srow_z[2] * vec[2] + hdr.srow_z[3];
#ifdef __LITTLE_ENDIAN__ // mgh data ALWAYS big endian!
	nifti_swap_4bytes(7, &mgh.version);
	nifti_swap_2bytes(1, &mgh.goodRASFlag);
	nifti_swap_4bytes(15, &mgh.spacingX);
#endif
	for (int i = 0; i < kMGHpad; i++)
		mgh.pad[i] = 0;
	// write the data
	char fname[2048] = {""};
	strcpy(fname, niiFilename);
#ifdef __LITTLE_ENDIAN__		// mgh data ALWAYS big endian!
	swapEndian(&hdr, im, true); // byte-swap endian (e.g. little->big)
#endif
	int mghErr = 0;
	if (isGz) {
		strcat(fname, ".mgz");
		mghErr = (writeMghGz(fname, mgh, footer, im, imgsz, opts.gzLevel) != EXIT_SUCCESS);
	} else {
		strcat(fname, ".mgh");
		FILE *fp = fopen(fname, "wb");
		if (!fp) {
			mghErr = 1;
		} else {
			size_t w1 = fwrite(&mgh, sizeof(Tmgh), 1, fp);
			size_t w2 = fwrite(&im[0], imgsz, 1, fp);
			size_t w3 = fwrite(&footer, sizeof(TmghFooter), 1, fp);
			int closeErr = (fclose(fp) != 0);
			if (w1 != 1 || w2 != 1 || w3 != 1 || closeErr) {
				remove(fname); // do not leave a truncated .mgh that looks valid
				mghErr = 1;
			}
		}
	}
#ifdef __LITTLE_ENDIAN__		 // mgh data ALWAYS big endian!
	swapEndian(&hdr, im, false); // unswap: restore caller's image (even on error)
#endif
	if (mghErr) {
		printError("Unable to write %s (disk full?)\n", fname);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
} // nii_saveMGH()

int nii_saveNRRD(char *niiFilename, struct nifti_1_header hdr, unsigned char *im, struct TDCMopts opts, struct TDICOMdata d, struct TDTI4D *dti4D, int numDTI) {
	int n, nDim = hdr.dim[0];
	// printMessage("NRRD writer is experimental\n");
	if (nDim < 1)
		return EXIT_FAILURE;
	if (opts.isZStd) {
		printWarning("zStd not supported by NRRD. Saving uncompressed.\n");
	}
	bool isGz = opts.isGz;
	size_t imgsz = nii_ImgBytes(hdr);
	if ((isGz) && (imgsz >= 2147483647)) {
		printWarning("Saving huge image uncompressed (many GZip tools have 2 Gb limit).\n");
		isGz = false;
	}
	char fname[2048] = {""};
	strcpy(fname, niiFilename);
	if (isGz)
		strcat(fname, ".nhdr"); // nrrd or nhdr
	else
		strcat(fname, ".nrrd"); // nrrd or nhdr
	FILE *fp = fopen(fname, "wb");
	if (fp == NULL) { // permission / bad path / fd exhaustion: fail closed, do not deref
		printError("Unable to create %s\n", fname);
		return EXIT_FAILURE;
	}
	fprintf(fp, "NRRD0005\n");
	fprintf(fp, "# Complete NRRD file format specification at:\n");
	fprintf(fp, "# http://teem.sourceforge.net/nrrd/format.html\n");
	fprintf(fp, "# dcm2niix %s NRRD export transforms by Tashrif Billah\n", kDCMdate);
	char rgbNoneStr[10] = {""};
	// type tag
	switch (hdr.datatype) {
	case DT_RGB24:
		fprintf(fp, "type: uint8\n");
		strcpy(rgbNoneStr, " none");
		break;
	case DT_UINT8:
		fprintf(fp, "type: uint8\n");
		break;
	case DT_INT16:
		fprintf(fp, "type: int16\n");
		break;
	case DT_UINT16:
		fprintf(fp, "type: uint16\n");
		break;
	case DT_FLOAT32:
		fprintf(fp, "type: float\n");
		break;
	case DT_INT32:
		fprintf(fp, "type: int32\n");
		break;
	case DT_FLOAT64:
		fprintf(fp, "type: double\n");
		break;
	default:
		printError("Unknown NRRD datatype %d\n", hdr.datatype);
		fclose(fp);
		remove(fname); // do not leave a partial header for an unsupported type
		return EXIT_FAILURE;
	}
	// dimension tag
	if (hdr.datatype == DT_RGB24)
		fprintf(fp, "dimension: %d\n", nDim + 1); // RGB is first dimension
	else
		fprintf(fp, "dimension: %d\n", nDim);
	// space tag: omitted for uncalibrated tomosynthesis, which has no scanner coordinates
	if (!d.isUncalibratedTomo)
		fprintf(fp, "space: right-anterior-superior\n");
	// sizes tag
	fprintf(fp, "sizes:");
	if (hdr.datatype == DT_RGB24)
		fprintf(fp, " 3");
	for (int i = 1; i <= hdr.dim[0]; i++)
		fprintf(fp, " %d", hdr.dim[i]);
	fprintf(fp, "\n");
	// thicknesses
	if ((d.zThick > 0.0) && (nDim >= 3)) {
		fprintf(fp, "thicknesses: NaN NaN %g", d.zThick);
		int n = 3;
		while (n < nDim) {
			fprintf(fp, " NaN");
			n++;
		}
		fprintf(fp, "\n");
	}
	// byteskip only for .nhdr, not .nrrd
	if (littleEndianPlatform()) // raw data in native format
		fprintf(fp, "endian: little\n");
	else
		fprintf(fp, "endian: big\n");
	if (isGz) {
		fprintf(fp, "encoding: gzip\n");
		strcpy(fname, niiFilename);
		strcat(fname, ".raw.gz");
		char basefname[2048] = {""};
		getFileNameX(basefname, fname, 2048);
		fprintf(fp, "data file: %s\n", basefname);
	} else
		fprintf(fp, "encoding: raw\n");
	if (!d.isUncalibratedTomo) {
		fprintf(fp, "space units: \"mm\" \"mm\" \"mm\"\n");
		// origin
		fprintf(fp, "space origin: (%g,%g,%g)\n", hdr.srow_x[3], hdr.srow_y[3], hdr.srow_z[3]);
		// space directions:
		fprintf(fp, "space directions:%s (%g,%g,%g) (%g,%g,%g) (%g,%g,%g)", rgbNoneStr, hdr.srow_x[0], hdr.srow_y[0], hdr.srow_z[0],
				hdr.srow_x[1], hdr.srow_y[1], hdr.srow_z[1], hdr.srow_x[2], hdr.srow_y[2], hdr.srow_z[2]);
		n = 3;
		while (n < nDim) {
			fprintf(fp, " none");
			n++;
		}
		fprintf(fp, "\n");
	}
	// centerings tag
	if (hdr.dim[0] < 4) //*check RGB, more dims
		fprintf(fp, "centerings:%s cell cell cell\n", rgbNoneStr);
	else
		fprintf(fp, "centerings:%s cell cell cell ???\n", rgbNoneStr);
	// kinds tag
	fprintf(fp, "kinds:");
	if (hdr.datatype == DT_RGB24)
		fprintf(fp, " RGB-color");
	n = 0;
	while ((n < nDim) && (n < 3)) {
		fprintf(fp, " space"); // dims 1..3
		n++;
	}
	while (n < nDim) {
		fprintf(fp, " list"); // dims 4..7
		n++;
	}
	fprintf(fp, "\n");
	// http://teem.sourceforge.net/nrrd/format.html
	bool isFloat = (hdr.datatype == DT_FLOAT64) || (hdr.datatype == DT_FLOAT32);
	if (((!isSameFloat(hdr.scl_inter, 0.0)) || (!isSameFloat(hdr.scl_slope, 1.0))) && (!isFloat)) {
		// http://teem.sourceforge.net/nrrd/format.html
		double dtMin = 0.0; // DT_UINT8, DT_RGB24, DT_UINT16
		if (hdr.datatype == DT_INT16)
			dtMin = -32768.0;
		if (hdr.datatype == DT_INT32)
			dtMin = -2147483648.0;
		fprintf(fp, "oldmin: %8.8f\n", (dtMin * hdr.scl_slope) + hdr.scl_inter);
		double dtMax = 255.00; // DT_UINT8, DT_RGB24
		if (hdr.datatype == DT_INT16)
			dtMax = 32767.0;
		if (hdr.datatype == DT_UINT16)
			dtMax = 65535.0;
		if (hdr.datatype == DT_INT32)
			dtMax = 2147483647.0;
		fprintf(fp, "oldmax: %8.8f\n", (dtMax * hdr.scl_slope) + hdr.scl_inter);
	}
	// Slicer DWIconvert values
	if (d.modality == kMODALITY_MR)
		fprintf(fp, "DICOM_0008_0060_Modality:=MR\n");
	if (d.modality == kMODALITY_CT)
		fprintf(fp, "DICOM_0008_0060_Modality:=CT\n");
	if (d.manufacturer == kMANUFACTURER_SIEMENS)
		fprintf(fp, "DICOM_0008_0070_Manufacturer:=SIEMENS\n");
	if (d.manufacturer == kMANUFACTURER_PHILIPS)
		fprintf(fp, "DICOM_0008_0070_Manufacturer:=Philips Medical Systems\n");
	if (d.manufacturer == kMANUFACTURER_GE)
		fprintf(fp, "DICOM_0008_0070_Manufacturer:=GE MEDICAL SYSTEMS\n");
	if (strlen(d.manufacturersModelName) > 0)
		fprintf(fp, "DICOM_0008_1090_ManufacturerModelName:=%s\n", d.manufacturersModelName);
	if (strlen(d.scanOptions) > 0)
		fprintf(fp, "DICOM_0018_0022_ScanOptions:=%s\n", d.scanOptions);
	if (d.is2DAcq)
		fprintf(fp, "DICOM_0018_0023_MRAcquisitionType:=2D\n");
	if (d.is3DAcq)
		fprintf(fp, "DICOM_0018_0023_MRAcquisitionType:=3D\n");
	// if (strlen(d.mrAcquisitionType) > 0) fprintf(fp,"DICOM_0018_0023_MRAcquisitionType:=%s\n",d.mrAcquisitionType);
	if (d.TR > 0.0)
		fprintf(fp, "DICOM_0018_0080_RepetitionTime:=%g\n", d.TR);
	if ((d.TE > 0.0) && (!d.isXRay))
		fprintf(fp, "DICOM_0018_0081_EchoTime:=%g\n", d.TE);
	if ((d.TE > 0.0) && (d.isXRay))
		fprintf(fp, "DICOM_0018_1152_XRayExposure:=%g\n", d.TE);
	if (d.numberOfAverages > 0.0)
		fprintf(fp, "DICOM_0018_0083_NumberOfAverages:=%g\n", d.numberOfAverages);
	if (d.fieldStrength > 0.0)
		fprintf(fp, "DICOM_0018_0087_MagneticFieldStrength:=%g\n", d.fieldStrength);
	if (strlen(d.softwareVersions) > 0)
		fprintf(fp, "DICOM_0018_1020_SoftwareVersions:=%s\n", d.softwareVersions);
	if (d.flipAngle > 0.0)
		fprintf(fp, "DICOM_0018_1314_FlipAngle:=%g\n", d.flipAngle);
	// multivolume but NOT DTI, e.g. fMRI/DCE see https://www.slicer.org/wiki/Documentation/4.4/Modules/MultiVolumeExplorer
	//  https://github.com/QIICR/PkModeling/blob/master/PkSolver/IO/MultiVolumeMetaDictReader.cxx#L34-L58
	//  for "MultiVolume.FrameLabels:="
	//  https://www.slicer.org/wiki/Documentation/4.4/Modules/MultiVolumeExplorer
	//  for "axis 0 index values:="
	//  https://github.com/mhe/pynrrd/issues/71
	//  "I don't know if it is a good idea for dcm2niix to mimic Slicer converter tags" Andrey Fedorov
	/*
	if ((nDim > 3) && (hdr.dim[4] > 1) && (numDTI < 1)) {
		if ((d.TE > 0.0) && (!d.isXRay)) fprintf(fp,"MultiVolume.DICOM.EchoTime:=%g\n",d.TE);
		if (d.flipAngle > 0.0) fprintf(fp,"MultiVolume.DICOM.FlipAngle:=%g\n",d.flipAngle);
		if (d.TR > 0.0) fprintf(fp,"MultiVolume.DICOM.RepetitionTime:=%g\n",d.TR);
		fprintf(fp,"MultiVolume.FrameIdentifyingDICOMTagName:=TriggerTime\n");
		fprintf(fp,"MultiVolume.FrameIdentifyingDICOMTagUnits:=ms\n");
		fprintf(fp,"MultiVolume.FrameLabels:=");
		double frameTime = d.TR;
		if (d.triggerDelayTime > 0.0)
			frameTime = d.triggerDelayTime / (hdr.dim[4] - 1); //GE dce data
		for (int i = 0; i < (hdr.dim[4]-1); i++)
			fprintf(fp,"%g,", i * frameTime);
		fprintf(fp,"%g\n", (hdr.dim[4]-1) * frameTime);
		fprintf(fp,"MultiVolume.NumberOfFrames:=%d\n",hdr.dim[4]);
	} */
	// DWI values
	if ((nDim > 3) && (numDTI > 0) && (numDTI < kMaxDTI4D)) {
		mat33 inv;
		LOAD_MAT33(inv, hdr.pixdim[1], 0.0, 0.0, 0.0, hdr.pixdim[2], 0.0, 0.0, 0.0, hdr.pixdim[3]);
		inv = nifti_mat33_inverse(inv);
		mat33 s;
		LOAD_MAT33(s, hdr.srow_x[0], hdr.srow_x[1], hdr.srow_x[2],
				   hdr.srow_y[0], hdr.srow_y[1], hdr.srow_y[2],
				   hdr.srow_z[0], hdr.srow_z[1], hdr.srow_z[2]);
		mat33 mf = nifti_mat33_mul(inv, s);
		fprintf(fp, "measurement frame: (%g,%g,%g) (%g,%g,%g) (%g,%g,%g)\n",
				mf.m[0][0], mf.m[1][0], mf.m[2][0],
				mf.m[0][1], mf.m[1][1], mf.m[2][1],
				mf.m[0][2], mf.m[1][2], mf.m[2][2]);
		// modality tag
		fprintf(fp, "modality:=DWMRI\n");
		float b_max = 0.0;
		for (int i = 0; i < numDTI; i++)
			if (dti4D->S[i].V[0] > b_max)
				b_max = dti4D->S[i].V[0];
		fprintf(fp, "DWMRI_b-value:=%g\n", b_max);
		// gradient tag, e.g. DWMRI_gradient_0000:=0.0 0.0 0.0
		float minBvalThreshold = 6.0;
		if (d.manufacturer == kMANUFACTURER_SIEMENS)
			minBvalThreshold = 50.0;
		for (int i = 0; i < numDTI; i++) {
			float factor = 0.0;
			if (b_max > 0)
				factor = sqrt(dti4D->S[i].V[0] / b_max);
			if ((dti4D->S[i].V[0] > minBvalThreshold) && (isSameFloatGE(0.0, dti4D->S[i].V[1])) && (isSameFloatGE(0.0, dti4D->S[i].V[2])) && (isSameFloatGE(0.0, dti4D->S[i].V[3]))) {
				// On May 2, 2019, at 10:47 AM, Gordon L. Kindlmann <> wrote:
				//(assuming b_max 2000, we write "isotropic" for the b=2000 isotropic image, and specify the b-value if it is an isotropic image but not b-bax
				//  DWMRI_gradient_0003:=isotropic b=1000
				//  DWMRI_gradient_0004:=isotropic
				if (isSameFloatGE(b_max, dti4D->S[i].V[0]))
					fprintf(fp, "DWMRI_gradient_%04d:=isotropic\n", i);
				else
					fprintf(fp, "DWMRI_gradient_%04d:=isotropic b=%g\n", i, dti4D->S[i].V[0]);
			} else
				fprintf(fp, "DWMRI_gradient_%04d:=%.17g %.17g %.17g\n", i, factor * dti4D->S[i].V[1], factor * dti4D->S[i].V[2], factor * dti4D->S[i].V[3]);
			// printf("%g = %g %g %g>>>>\n",dti4D->S[i].V[0], dti4D->S[i].V[1],dti4D->S[i].V[2],dti4D->S[i].V[3]);
		}
	}
	fprintf(fp, "\n"); // blank line: end of NRRD header
	size_t imgW = 1;
	if (!isGz)
		imgW = fwrite(&im[0], imgsz, 1, fp);
	int streamErr = ferror(fp); // covers the header fprintf + (uncompressed) image fwrite
	int closeErr = (fclose(fp) != 0);
	if (streamErr || closeErr || (!isGz && imgW != 1)) {
		printError("Unable to write %s (disk full?)\n", fname);
		remove(fname);
		return EXIT_FAILURE;
	}
	if (!isGz)
		return EXIT_SUCCESS;
	// below: gzip file. The detached .nhdr header was just written and references
	// <stem>.raw.gz. `fname` was already changed to the .raw.gz target by the
	// header writer (~L6024), so derive the header name from niiFilename and remove
	// it on ANY data-step failure (internal-gz, no-zlib, or external pigz) so a
	// header never points at missing/partial data.
	char nhdrName[2048] = "";
	strcpy(nhdrName, niiFilename);
	strcat(nhdrName, ".nhdr");
#ifdef myDisableZLib
	if (strlen(opts.pigzname) < 1) { // internal compression
		printError("Compiled without gz support, unable to compress %s\n", fname);
		remove(nhdrName);
		return EXIT_FAILURE;
	}
#else
	if (strlen(opts.pigzname) < 1) { // internal compression
		int gzret = writeNiiGz(fname, hdr, im, imgsz, opts.gzLevel, true);
		if (gzret != EXIT_SUCCESS)
			remove(nhdrName); // writeNiiGz removed its own .raw.gz; drop the orphan header too
		return gzret;
	}
#endif
	// below pigz: write a .raw staging file, then compress it externally
	strcpy(fname, niiFilename); // without gz
	strcat(fname, ".raw");
	fp = fopen(fname, "wb");
	if (fp == NULL) {
		printError("Unable to create %s\n", fname);
		remove(nhdrName);
		return EXIT_FAILURE;
	}
	size_t rawW = fwrite(&im[0], imgsz, 1, fp);
	int rawCloseErr = (fclose(fp) != 0);
	if (rawW != 1 || rawCloseErr) {
		printError("Unable to write %s (disk full?)\n", fname);
		remove(fname);
		remove(nhdrName);
		return EXIT_FAILURE;
	}
	if (pigz_File(fname, opts, imgsz) != EXIT_SUCCESS) {
		remove(nhdrName); // header would otherwise orphan a missing/partial .raw.gz
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
} // nii_saveNRRD()

enum TZipMethod { zmZlib,
				  zmGzip,
				  zmBase64 };

#ifdef myEnableJNIFTI
#ifdef Z_DEFLATED

int zmat_run(const size_t inputsize, unsigned char *inputstr, size_t *outputsize, unsigned char **outputbuf, const int zipid, int *ret, const int iscompress) {
	z_stream zs;
	size_t buflen[2] = {0};
	*outputbuf = NULL;

	zs.zalloc = Z_NULL;
	zs.zfree = Z_NULL;
	zs.opaque = Z_NULL;

	if (inputsize == 0)
		return -1;

	if (iscompress) {
		/** perform compression or encoding */
		if (zipid == zmBase64) {
			/** base64 encoding  */
			*outputbuf = base64_encode((const unsigned char *)inputstr, inputsize, outputsize);
		} else if (zipid == zmZlib || zipid == zmGzip) {
			/** zlib (.zip) or gzip (.gz) compression  */
			if (zipid == zmZlib) {
				if (deflateInit(&zs, (iscompress > 0) ? Z_DEFAULT_COMPRESSION : (-iscompress)) != Z_OK)
					return -2;
			} else {
				if (deflateInit2(&zs, (iscompress > 0) ? Z_DEFAULT_COMPRESSION : (-iscompress), Z_DEFLATED, 15 | 16, MAX_MEM_LEVEL, Z_DEFAULT_STRATEGY) != Z_OK)
					return -2;
			}
			buflen[0] = deflateBound(&zs, inputsize);
			*outputbuf = (unsigned char *)malloc(buflen[0]);
			zs.avail_in = inputsize;		/* size of input, string + terminator*/
			zs.next_in = (Bytef *)inputstr; /* input char array*/
			zs.avail_out = buflen[0];		/* size of output*/

			zs.next_out = (Bytef *)(*outputbuf); /*(Bytef *)(); // output char array*/

			*ret = deflate(&zs, Z_FINISH);
			*outputsize = zs.total_out;
			if (*ret != Z_STREAM_END && *ret != Z_OK)
				return -3;
			deflateEnd(&zs);
		} else {
			return -7;
		}
	} else {
		/** perform decompression or decoding */
		if (zipid == zmBase64) {
			/** base64 decoding  */
			*outputbuf = base64_decode((const unsigned char *)inputstr, inputsize, outputsize);
		} else if (zipid == zmZlib || zipid == zmGzip) {
			/** zlib (.zip) or gzip (.gz) decompression */
			int count = 1;
			if (zipid == zmZlib) {
				if (inflateInit(&zs) != Z_OK)
					return -2;
			} else {
				if (inflateInit2(&zs, 15 | 32) != Z_OK)
					return -2;
			}

			buflen[0] = inputsize * 20;
			*outputbuf = (unsigned char *)malloc(buflen[0]);

			zs.avail_in = inputsize;  /* size of input, string + terminator*/
			zs.next_in = inputstr;	  /* input char array*/
			zs.avail_out = buflen[0]; /* size of output*/

			zs.next_out = (Bytef *)(*outputbuf); /*(Bytef *)(); // output char array*/

			while ((*ret = inflate(&zs, Z_SYNC_FLUSH)) != Z_STREAM_END && count <= 10) {
				*outputbuf = (unsigned char *)realloc(*outputbuf, (buflen[0] << count));
				zs.next_out = (Bytef *)(*outputbuf + (buflen[0] << (count - 1)));
				zs.avail_out = (buflen[0] << (count - 1)); /* size of output*/
				count++;
			}
			*outputsize = zs.total_out;
			if (*ret != Z_STREAM_END && *ret != Z_OK)
				return -3;
			inflateEnd(&zs);
		} else {
			return -7;
		}
	}
	return 0;
}

#endif // Z_DEFLATED

int jnifti_lookup(int *keyid, int keylen, int val) {
	for (int i = 0; i < keylen; i++) {
		if (val == keyid[i]) {
			return i;
		}
	}
	return keylen; /*last element is unknown type ""*/
}

void write_ubjsonint(void *dat, int bytelen, int count, FILE *fp) {
	void *tmp = malloc(count * bytelen);
	memcpy(tmp, dat, count * bytelen);
	if (!littleEndianPlatform()) {
		if (bytelen == 2)
			nifti_swap_2bytes(count, tmp);
		else if (bytelen == 4)
			nifti_swap_4bytes(count, tmp);
		else if (bytelen == 8)
			nifti_swap_8bytes(count, tmp);
	}
	fwrite(tmp, count, bytelen, fp);
	free(tmp);
}

int nii_savebnii(char *bniifile, struct nifti_1_header hdr, unsigned char *im, struct TDCMopts opts, unsigned char ndim,
				 size_t totalbytes, const char *dtype, const char *slicetype, const char *intent, const char *lunit, const char *tunit,
				 const char *jdtype, int jdataelemlen, char jdatamarker) {
	int markerlen = 0, dim[8] = {0};
	const char *output[] = {
		"{",
		"N", "", "_DataInfo_", "{",
		"N", "", "JNIFTIVersion", "S", "", "0.5",
		"N", "", "Comment", "S", "", "Created by dcm2niix and NeuroJSON (http://neurojson.org)",
		"N", "", "AnnotationFormat", "S", "", "https://github.com/NeuroJSON/jnifti/blob/master/JNIfTI_specification.md",
		"N", "", "SerialFormat", "S", "", "https://github.com/NeuroJSON/bjdata/blob/master/Binary_JData_Specification.md",
		"N", "", "Parser", "{",
		"N", "", "Python", "S", "", "https://pypi.org/project/jdata\thttps://pypi.org/project/bjdata",
		"N", "", "MATLAB", "S", "", "https://github.com/NeuroJSON/jnifty",
		"N", "", "JavaScript", "S", "", "https://github.com/NeuroJSON/jsdata",
		"}",
		"}",
		"N", "", "NIFTIHeader", "{",
		"N", "", "NIIHeaderSize", "l", "?1",
		"N", "", "Dim", "[$I#U", "?2", "?3",
		"N", "", "Param1", "d", "?4",
		"N", "", "Param2", "d", "?5",
		"N", "", "Param3", "d", "?6",
		"N", "", "Intent", "S", "", "?7",
		"N", "", "DataType", "S", "", "?8",
		"N", "", "BitDepth", "U", "?9",
		"N", "", "FirstSliceID", "I", "?10",
		"N", "", "VoxelSize", "[$d#U", "?11", "?12",
		"N", "", "Orientation", "{",
		"N", "", "x", "S", "U\x01", "?13",
		"N", "", "y", "S", "", "a",
		"N", "", "z", "S", "", "s",
		"}",
		"N", "", "ScaleSlope", "d", "?14",
		"N", "", "ScaleOffset", "d", "?15",
		"N", "", "LastSliceID", "I", "?16",
		"N", "", "SliceType", "S", "", "?17",
		"N", "", "Unit", "{",
		"N", "", "L", "S", "", "?18",
		"N", "", "T", "S", "", "?19",
		"}",
		"N", "", "MaxIntensity", "d", "?20",
		"N", "", "MinIntensity", "d", "?21",
		"N", "", "SliceTime", "d", "?22",
		"N", "", "TimeOffset", "d", "?23",
		"N", "", "Description", "S", "", "?24",
		"N", "", "AuxFile", "S", "", "?25",
		"N", "", "QForm", "I", "?26",
		"N", "", "SForm", "I", "?27",
		"N", "", "Quatern", "{",
		"N", "", "b", "d", "?28",
		"N", "", "c", "d", "?29",
		"N", "", "d", "d", "?30",
		"}",
		"N", "", "QuaternOffset", "{",
		"N", "", "x", "d", "?31",
		"N", "", "y", "d", "?32",
		"N", "", "z", "d", "?33",
		"}",
		"N", "", "Affine", "[$d#[$U#U\x02\x03\x04", "?34", // Affine is a 2D (\x02) 3x4 (\x03\x04) float [d] matrix
		"N", "", "Name", "S", "", "?35",
		"N", "", "NIIFormat", "S", "", "?36",
		"N", "", "NIIByteOffset", "l", "?37",
		"}",
		"N", "", "NIFTIData", "{",
		"N", "", "_ArrayType_", "S", "", "?38",
		"N", "", "_ArraySize_", "[$l#U", "?39", "?40",
		"N", "", "_ArrayOrder_", "S", "", "c", // NIfTI array is column-major
#ifdef Z_DEFLATED
		"N", "", "_ArrayZipType_", "S", "", "?41",
		"N", "", "_ArrayZipSize_", "l", "?42",
		"N", "", "_ArrayZipData_", "[$U#", "", "?43",
#else
		"N", "", "_ArrayData_", "[$U#", "", "?41",
#endif
		"}",
		"}"};
	FILE *fp = fopen(bniifile, "wb");
	if (fp == NULL)
		return EXIT_FAILURE;

	markerlen = sizeof(output) / sizeof(char *);
	for (int i = 1; i < 8; i++)
		dim[i - 1] = hdr.dim[i];
	if (jdataelemlen > 1)
		dim[ndim++] = jdataelemlen;

	for (int i = 0; i < markerlen; i++) {
		int slen = strlen(output[i]);
		if (slen > 0 && output[i][0] != '?') { // take care all name-tags and constant string values
			if (!(slen == 1 && output[i][0] == 'N'))
				fwrite(output[i], 1, slen, fp);
			if (slen == 1 && (output[i][0] == 'N' || output[i][0] == 'S') && i + 2 < markerlen && output[i + 1][0] == '\0' && output[i + 2][0] != '?') {
				unsigned int keylen = strlen(output[i + 2]);
				if (keylen < 256) {
					unsigned char keylenbyte = keylen;
					fputc('U', fp);
					fwrite(&keylenbyte, 1, sizeof(keylenbyte), fp);
				} else {
					fputc('l', fp);
					write_ubjsonint(&keylen, sizeof(keylen), 1, fp);
				}
			}
		} else if (slen > 0) {
			int slotid = 0;
			if (sscanf(output[i], "\?%d", &slotid) == 1 && slotid > 0) {
				unsigned char *compressed = NULL;
				size_t compressedbytes;
				int ret = 0, status = 0;
				switch (slotid) { // mapping data to the pre-defined slots in the form of "?number" in the template
				case 1: {
					write_ubjsonint(&hdr.sizeof_hdr, sizeof(hdr.sizeof_hdr), 1, fp);
					break;
				}
				case 2: {
					fputc(ndim, fp);
					break;
				}
				case 3: {
					write_ubjsonint(hdr.dim + 1, sizeof(hdr.dim[0]), ndim, fp);
					break;
				}
				case 4: {
					write_ubjsonint(&hdr.intent_p1, 1, sizeof(hdr.intent_p1), fp);
					break;
				}
				case 5: {
					write_ubjsonint(&hdr.intent_p2, 1, sizeof(hdr.intent_p2), fp);
					break;
				}
				case 6: {
					write_ubjsonint(&hdr.intent_p3, 1, sizeof(hdr.intent_p3), fp);
					break;
				}
				case 7: {
					unsigned char val = strlen(intent);
					fputc('U', fp);
					fputc(val, fp);
					fwrite(intent, 1, val, fp);
					break;
				}
				case 8: {
					unsigned char val = strlen(dtype);
					fputc('U', fp);
					fputc(val, fp);
					fwrite(dtype, 1, val, fp);
					break;
				}
				case 9: {
					fputc(hdr.bitpix, fp);
					break;
				}
				case 10: {
					write_ubjsonint(&hdr.slice_start, sizeof(hdr.slice_start), 1, fp);
					break;
				}
				case 11: {
					fputc(ndim, fp);
					break;
				}
				case 12: {
					write_ubjsonint(&hdr.pixdim[1], ndim, sizeof(hdr.pixdim[1]), fp);
					break;
				}
				case 13: {
					fputc((int)hdr.pixdim[0] ? 'l' : 'r', fp);
					break;
				}
				case 14: {
					write_ubjsonint(&hdr.scl_slope, 1, sizeof(hdr.scl_slope), fp);
					break;
				}
				case 15: {
					write_ubjsonint(&hdr.scl_inter, 1, sizeof(hdr.scl_inter), fp);
					break;
				}
				case 16: {
					write_ubjsonint(&hdr.slice_end, sizeof(hdr.slice_end), 1, fp);
					break;
				}
				case 17: {
					unsigned char val = strlen(slicetype);
					fputc('U', fp);
					fputc(val, fp);
					fwrite(slicetype, 1, val, fp);
					break;
				}
				case 18: {
					unsigned char val = strlen(lunit);
					fputc('U', fp);
					fputc(val, fp);
					fwrite(lunit, 1, val, fp);
					break;
				}
				case 19: {
					unsigned char val = strlen(tunit);
					fputc('U', fp);
					fputc(val, fp);
					fwrite(tunit, 1, val, fp);
					break;
				}
				case 20: {
					write_ubjsonint(&hdr.cal_max, 1, sizeof(hdr.cal_max), fp);
					break;
				}
				case 21: {
					write_ubjsonint(&hdr.cal_min, 1, sizeof(hdr.cal_min), fp);
					break;
				}
				case 22: {
					write_ubjsonint(&hdr.slice_duration, 1, sizeof(hdr.slice_duration), fp);
					break;
				}
				case 23: {
					write_ubjsonint(&hdr.toffset, 1, sizeof(hdr.toffset), fp);
					break;
				}
				case 24: {
					unsigned char val = strlen(hdr.descrip);
					fputc('U', fp);
					fputc(val, fp);
					fwrite(hdr.descrip, 1, val, fp);
					break;
				}
				case 25: {
					unsigned char val = strlen(hdr.aux_file);
					fputc('U', fp);
					fputc(val, fp);
					fwrite(hdr.aux_file, 1, val, fp);
					break;
				}
				case 26: {
					write_ubjsonint(&hdr.qform_code, sizeof(hdr.qform_code), 1, fp);
					break;
				}
				case 27: {
					write_ubjsonint(&hdr.sform_code, sizeof(hdr.sform_code), 1, fp);
					break;
				}
				case 28: {
					write_ubjsonint(&hdr.quatern_b, 1, sizeof(hdr.quatern_b), fp);
					break;
				}
				case 29: {
					write_ubjsonint(&hdr.quatern_c, 1, sizeof(hdr.quatern_c), fp);
					break;
				}
				case 30: {
					write_ubjsonint(&hdr.quatern_d, 1, sizeof(hdr.quatern_d), fp);
					break;
				}
				case 31: {
					write_ubjsonint(&hdr.qoffset_x, 1, sizeof(hdr.qoffset_x), fp);
					break;
				}
				case 32: {
					write_ubjsonint(&hdr.qoffset_y, 1, sizeof(hdr.qoffset_y), fp);
					break;
				}
				case 33: {
					write_ubjsonint(&hdr.qoffset_z, 1, sizeof(hdr.qoffset_z), fp);
					break;
				}
				case 34: {
					write_ubjsonint(&hdr.srow_x[0], 4, sizeof(hdr.srow_x[0]), fp);
					write_ubjsonint(&hdr.srow_y[0], 4, sizeof(hdr.srow_y[0]), fp);
					write_ubjsonint(&hdr.srow_z[0], 4, sizeof(hdr.srow_z[0]), fp);
					break;
				}
				case 35: {
					unsigned char val = strlen(hdr.intent_name);
					fputc('U', fp);
					fputc(val, fp);
					fwrite(hdr.intent_name, 1, val, fp);
					break;
				}
				case 36: {
					unsigned char val = strlen(hdr.magic);
					fputc('U', fp);
					fputc(val, fp);
					fwrite(hdr.magic, 1, val, fp);
					break;
				}
				case 37: {
					int val = hdr.vox_offset;
					write_ubjsonint(&val, sizeof(val), 1, fp);
					break;
				}
				case 38: {
					unsigned char val = strlen(jdtype);
					fputc('U', fp);
					fputc(val, fp);
					fwrite(jdtype, 1, val, fp);
					break;
				}
				case 39: {
					fputc(ndim, fp);
					break;
				}
				case 40: {
					write_ubjsonint(dim, sizeof(dim[0]), ndim, fp);
					if (!opts.isGz) {
						const char *datastub = "U\x0b_ArrayData_[$";
						fwrite(datastub, 1, strlen(datastub), fp);
						fputc(jdatamarker, fp);
						fputc('#', fp);

						size_t totalelem = (totalbytes / (hdr.bitpix >> 3));
						unsigned int clen = totalelem;
						if ((size_t)clen == totalelem) {
							fputc('l', fp);
							write_ubjsonint(&clen, sizeof(clen), 1, fp);
						} else {
							fputc('L', fp);
							write_ubjsonint(&totalelem, sizeof(totalelem), 1, fp);
						}
						fwrite(im, 1, totalbytes, fp);
						fputc('}', fp); // end of NIFTIData
						fputc('}', fp); // end of the root object
					}
					break;
				}
#ifdef Z_DEFLATED
				case 41: {
					fputc('U', fp);
					fputc(4, fp);
					fwrite("zlib", 1, 4, fp);
					break;
				}
				case 42: {
					unsigned int val = (totalbytes / (hdr.bitpix >> 3));
					write_ubjsonint(&val, sizeof(val), 1, fp);
					break;
				}
				case 43:
					ret = zmat_run(totalbytes, im, &compressedbytes, (unsigned char **)&compressed, zmZlib, &status, -opts.gzLevel);
					if (!ret) {
						unsigned int clen = compressedbytes;
						if ((size_t)clen == compressedbytes) {
							fputc('l', fp);
							write_ubjsonint(&clen, sizeof(clen), 1, fp);
						} else {
							fputc('L', fp);
							write_ubjsonint(&compressedbytes, sizeof(compressedbytes), 1, fp);
						}
						fwrite(compressed, 1, compressedbytes, fp);
					} else {
						printError("Failed to compress data stream, error code=%d, status code=%d\n", ret, status);
						return EXIT_FAILURE;
					}
					if (compressed)
						free(compressed);
					break;
#endif
				}
				if (!opts.isGz && slotid == 40)
					break;
			}
		}
	}
	fclose(fp);
	return EXIT_SUCCESS;
}

int nii_savejnii(char *niiFilename, struct nifti_1_header hdr, unsigned char *im, struct TDCMopts opts, struct TDICOMdata d, struct TDTI4D *dti4D, int numDTI) {
	// JNIfTI is a JSON wrapper to the NIfTI-1/2 format, supports both plain-text (.jnii) and binary (.bnii) formats
	// Specification:  https://github.com/NeuroJSON/jnifti/blob/master/JNIfTI_specification.md
	// jnii is a plain JSON file and can be parsed in nearly all JSON parsers; to decode the
	// embedded binary data as strings, the NIFTIData section can be be parsed in MATLAB using
	// jnifty (https://github.com/NeuroJSON/jnifty) and Python using jdata (https://github.com/NeuroJSON/pyjdata)

	FILE *fp;
	int dim[8] = {0}, ndim = 0; /* extra dimension in dim to hold the split data from complex voxel types, such as complex64 */

	cJSON *root = NULL, *info = NULL, *jhdr = NULL, *dat = NULL, *sub = NULL;
	char *jsonstr = NULL;
	size_t compressedbytes, totalbytes;
	unsigned char *compressed = NULL, *buf = NULL;

	/*jnifti converts code-based header fields to human-readable/standardized strings*/
	int datatypeidx;
	const char *datatypestr[] = {"uint8", "int16", "int32", "single", "complex64", "double",
								 "rgb24", "int8", "uint16", "uint32", "int64", "uint64",
								 "double128", "complex128", "complex256", "rgba32", ""};
	const char *jdatatypestr[] = {"uint8", "int16", "int32", "single", "double", "double",
								  "uint8", "int8", "uint16", "uint32", "int64", "uint64",
								  "uint8", "double", "uint8", "uint8", "uint8"};
	const char jdatamarker[] = {'U', 'I', 'l', 'd', 'D', 'D', 'U', 'i', 'u', 'm', 'L', 'M',
								'U', 'D', 'U', 'U', 'U'};
	unsigned char jdataelemlen[] = {1, 1, 1, 1, 2, 1, 3, 1, 1, 1, 1, 1, 16, 2, 32, 4, 1};
	int datatypeid[] = {NIFTI_TYPE_UINT8, NIFTI_TYPE_INT16, NIFTI_TYPE_INT32,
						NIFTI_TYPE_FLOAT32, NIFTI_TYPE_COMPLEX64, NIFTI_TYPE_FLOAT64,
						NIFTI_TYPE_RGB24, NIFTI_TYPE_INT8, NIFTI_TYPE_UINT16,
						NIFTI_TYPE_UINT32, NIFTI_TYPE_INT64, NIFTI_TYPE_UINT64,
						NIFTI_TYPE_FLOAT128, NIFTI_TYPE_COMPLEX128,
						NIFTI_TYPE_COMPLEX256, NIFTI_TYPE_RGBA32};

	int lunitidx, tunitidx;
	const char *unitstr[] = {"m", "mm", "um", "s", "ms", "us", "hz", "ppm", "rad", ""};
	int unitid[] = {NIFTI_UNITS_METER, NIFTI_UNITS_MM, NIFTI_UNITS_MICRON,
					NIFTI_UNITS_SEC, NIFTI_UNITS_MSEC, NIFTI_UNITS_USEC,
					NIFTI_UNITS_HZ, NIFTI_UNITS_PPM, NIFTI_UNITS_RADS};

	int slicetypeidx;
	const char *slicetypestr[] = {"", "seq+", "seq-", "alt+", "alt-", "alt2+", "alt2-", ""};
	int slicetypeid[] = {NIFTI_SLICE_UNKNOWN, NIFTI_SLICE_SEQ_INC,
						 NIFTI_SLICE_SEQ_DEC, NIFTI_SLICE_ALT_INC, NIFTI_SLICE_ALT_DEC,
						 NIFTI_SLICE_ALT_INC2, NIFTI_SLICE_ALT_DEC2};

	int intentidx;
	const char *intentstr[] = {"", "corr", "ttest", "ftest", "zscore", "chi2", "beta", "binomial",
							   "gamma", "poisson", "normal", "ncftest", "ncchi2", "logistic", "laplace",
							   "uniform", "ncttest", "weibull", "chi", "invgauss", "extval", "pvalue",
							   "logpvalue", "log10pvalue", "estimate", "label", "neuronames", "matrix",
							   "symmatrix", "dispvec", "vector", "point", "triangle", "quaternion",
							   "unitless", "tseries", "elem", "rgb", "rgba", "shape", ""};
	int intentid[] = {NIFTI_INTENT_NONE, NIFTI_INTENT_CORREL, NIFTI_INTENT_TTEST,
					  NIFTI_INTENT_FTEST, NIFTI_INTENT_ZSCORE, NIFTI_INTENT_CHISQ,
					  NIFTI_INTENT_BETA, NIFTI_INTENT_BINOM, NIFTI_INTENT_GAMMA,
					  NIFTI_INTENT_POISSON, NIFTI_INTENT_NORMAL, NIFTI_INTENT_FTEST_NONC,
					  NIFTI_INTENT_CHISQ_NONC, NIFTI_INTENT_LOGISTIC, NIFTI_INTENT_LAPLACE,
					  NIFTI_INTENT_UNIFORM, NIFTI_INTENT_TTEST_NONC, NIFTI_INTENT_WEIBULL,
					  NIFTI_INTENT_CHI, NIFTI_INTENT_INVGAUSS, NIFTI_INTENT_EXTVAL,
					  NIFTI_INTENT_PVAL, NIFTI_INTENT_LOGPVAL, NIFTI_INTENT_LOG10PVAL,
					  NIFTI_INTENT_ESTIMATE, NIFTI_INTENT_LABEL, NIFTI_INTENT_NEURONAME,
					  NIFTI_INTENT_GENMATRIX, NIFTI_INTENT_SYMMATRIX, NIFTI_INTENT_DISPVECT,
					  NIFTI_INTENT_VECTOR, NIFTI_INTENT_POINTSET, NIFTI_INTENT_TRIANGLE,
					  NIFTI_INTENT_QUATERNION, NIFTI_INTENT_DIMLESS, NIFTI_INTENT_TIME_SERIES,
					  NIFTI_INTENT_NODE_INDEX, NIFTI_INTENT_RGB_VECTOR, NIFTI_INTENT_RGBA_VECTOR,
					  NIFTI_INTENT_SHAPE};
	char fname[2048] = {""};
	strcpy(fname, niiFilename);
	if (opts.saveFormat == kSaveFormatBNII)
		strcat(fname, ".bnii");
	else
		strcat(fname, ".jnii");

	/* preprocess nifti header to convert to human-readable jnifti fields */
	totalbytes = nii_ImgBytes(hdr);
	ndim = hdr.dim[0];
	for (int i = 1; i < 8; i++)
		dim[i - 1] = hdr.dim[i];

	datatypeidx = jnifti_lookup(datatypeid, sizeof(datatypeid) / sizeof(int), hdr.datatype);
	slicetypeidx = jnifti_lookup(slicetypeid, sizeof(slicetypeid) / sizeof(int), hdr.slice_code);
	intentidx = jnifti_lookup(intentid, sizeof(intentid) / sizeof(int), hdr.intent_code);
	lunitidx = sizeof(unitid) / sizeof(unitid[0]);
	tunitidx = sizeof(unitid) / sizeof(unitid[0]);
	for (int i = 0; i < sizeof(unitid) / sizeof(unitid[0]); i++) {
		if (XYZT_TO_SPACE(hdr.xyzt_units) == unitid[i])
			lunitidx = i;
		else if (XYZT_TO_TIME(hdr.xyzt_units) == unitid[i])
			tunitidx = i;
	}

	if (opts.saveFormat == kSaveFormatBNII)
		return nii_savebnii(fname, hdr, im, opts, (unsigned char)ndim, totalbytes,
							datatypestr[datatypeidx], slicetypestr[slicetypeidx],
							intentstr[intentidx], unitstr[lunitidx], unitstr[tunitidx],
							jdatatypestr[datatypeidx], jdataelemlen[datatypeidx], jdatamarker[datatypeidx]);

	root = cJSON_CreateObject();

	/* write the "NIFTIHeader" section */
	cJSON_AddItemToObject(root, "_DataInfo_", info = cJSON_CreateObject());
	cJSON_AddStringToObject(info, "JNIFTIVersion", "0.5");
	cJSON_AddStringToObject(info, "Comment", "Created by dcm2niix and NeuroJSON (http://neurojson.org)");
	cJSON_AddStringToObject(info, "AnnotationFormat", "https://github.com/NeuroJSON/jnifti/blob/master/JNIfTI_specification.md");
	cJSON_AddStringToObject(info, "SerialFormat", "http://json.org");
	cJSON_AddItemToObject(info, "Parser", sub = cJSON_CreateObject());
	cJSON_AddStringToObject(sub, "Python", "https://pypi.org/project/jdata\thttps://pypi.org/project/bjdata");
	cJSON_AddStringToObject(sub, "MATLAB", "https://github.com/NeuroJSON/jnifty");
	cJSON_AddStringToObject(sub, "JavaScript", "https://github.com/NeuroJSON/jsdata");

	cJSON_AddItemToObject(root, "NIFTIHeader", jhdr = cJSON_CreateObject());
	cJSON_AddNumberToObject(jhdr, "NIIHeaderSize", hdr.sizeof_hdr);
	cJSON_AddItemToObject(jhdr, "Dim", cJSON_CreateIntArray(dim, ndim));
	cJSON_AddNumberToObject(jhdr, "Param1", hdr.intent_p1);
	cJSON_AddNumberToObject(jhdr, "Param2", hdr.intent_p2);
	cJSON_AddNumberToObject(jhdr, "Param3", hdr.intent_p3);
	cJSON_AddStringToObject(jhdr, "Intent", intentstr[intentidx]);
	cJSON_AddStringToObject(jhdr, "DataType", datatypestr[datatypeidx]);
	cJSON_AddNumberToObject(jhdr, "BitDepth", hdr.bitpix);
	cJSON_AddNumberToObject(jhdr, "FirstSliceID", hdr.slice_start);
	cJSON_AddItemToObject(jhdr, "VoxelSize", cJSON_CreateFloatArray(hdr.pixdim + 1, ndim));
	cJSON_AddItemToObject(jhdr, "Orientation", sub = cJSON_CreateObject());
	if ((int)hdr.pixdim[0])
		cJSON_AddStringToObject(sub, "x", "l");
	else
		cJSON_AddStringToObject(sub, "x", "r");
	cJSON_AddStringToObject(sub, "y", "a");
	cJSON_AddStringToObject(sub, "z", "s");
	cJSON_AddNumberToObject(jhdr, "ScaleSlope", hdr.scl_slope);
	cJSON_AddNumberToObject(jhdr, "ScaleOffset", hdr.scl_inter);
	cJSON_AddNumberToObject(jhdr, "LastSliceID", hdr.slice_end);

	cJSON_AddStringToObject(jhdr, "SliceType", slicetypestr[slicetypeidx]);
	cJSON_AddItemToObject(jhdr, "Unit", sub = cJSON_CreateObject());
	cJSON_AddStringToObject(sub, "L", unitstr[lunitidx]);
	cJSON_AddStringToObject(sub, "T", unitstr[tunitidx]);
	for (int i = 0; i < sizeof(unitid) / sizeof(unitid[0]); i++) {
		if (hdr.xyzt_units >= NIFTI_UNITS_HZ && hdr.xyzt_units == unitid[i])
			cJSON_AddStringToObject(sub, "Special", unitstr[i]);
	}
	cJSON_AddNumberToObject(jhdr, "MaxIntensity", hdr.cal_max);
	cJSON_AddNumberToObject(jhdr, "MinIntensity", hdr.cal_min);
	cJSON_AddNumberToObject(jhdr, "SliceTime", hdr.slice_duration);
	cJSON_AddNumberToObject(jhdr, "TimeOffset", hdr.toffset);
	cJSON_AddStringToObject(jhdr, "Description", hdr.descrip);
	cJSON_AddStringToObject(jhdr, "AuxFile", hdr.aux_file);
	cJSON_AddNumberToObject(jhdr, "QForm", hdr.qform_code);
	cJSON_AddNumberToObject(jhdr, "SForm", hdr.sform_code);
	cJSON_AddItemToObject(jhdr, "Quatern", sub = cJSON_CreateObject());
	cJSON_AddNumberToObject(sub, "b", hdr.quatern_b);
	cJSON_AddNumberToObject(sub, "c", hdr.quatern_c);
	cJSON_AddNumberToObject(sub, "d", hdr.quatern_d);
	cJSON_AddItemToObject(jhdr, "QuaternOffset", sub = cJSON_CreateObject());
	cJSON_AddNumberToObject(sub, "x", hdr.qoffset_x);
	cJSON_AddNumberToObject(sub, "y", hdr.qoffset_y);
	cJSON_AddNumberToObject(sub, "z", hdr.qoffset_z);
	cJSON_AddItemToObject(jhdr, "Affine", sub = cJSON_CreateArray());
	cJSON_AddItemToArray(sub, cJSON_CreateFloatArray(hdr.srow_x, 4));
	cJSON_AddItemToArray(sub, cJSON_CreateFloatArray(hdr.srow_y, 4));
	cJSON_AddItemToArray(sub, cJSON_CreateFloatArray(hdr.srow_z, 4));
	cJSON_AddStringToObject(jhdr, "Name", hdr.intent_name);
	cJSON_AddStringToObject(jhdr, "NIIFormat", hdr.magic);

	/* save depreciated header flags if non-trivial values are provided */
	if (hdr.vox_offset)
		cJSON_AddNumberToObject(jhdr, "NIIByteOffset", hdr.vox_offset);
	if (strlen(hdr.data_type))
		cJSON_AddStringToObject(jhdr, "A75DataTypeName", hdr.data_type);
	if (strlen(hdr.db_name))
		cJSON_AddStringToObject(jhdr, "A75DBName", hdr.db_name);
	if (hdr.extents)
		cJSON_AddNumberToObject(jhdr, "A75Extends", hdr.extents);
	if (hdr.session_error)
		cJSON_AddNumberToObject(jhdr, "A75SessionError", hdr.session_error);
	if (hdr.regular)
		cJSON_AddNumberToObject(jhdr, "A75DataTypeName", hdr.regular);
	if (hdr.glmax)
		cJSON_AddNumberToObject(jhdr, "A75GlobalMax", hdr.glmax);
	if (hdr.glmin)
		cJSON_AddNumberToObject(jhdr, "A75GlobalMin", hdr.glmin);

	/* the "NIFTIData" section stores volumetric data */
	cJSON_AddItemToObject(root, "NIFTIData", dat = cJSON_CreateObject());
	cJSON_AddStringToObject(dat, "_ArrayType_", jdatatypestr[datatypeidx]);
	if (jdataelemlen[datatypeidx] > 1)
		dim[ndim++] = jdataelemlen[datatypeidx];
	cJSON_AddItemToObject(dat, "_ArraySize_", cJSON_CreateIntArray(dim, ndim));
	cJSON_AddStringToObject(dat, "_ArrayOrder_", "c"); // NIfTI array is column-major

#ifdef Z_DEFLATED
	if (opts.isGz) {
		int ret = 0, status = 0;
		cJSON_AddStringToObject(dat, "_ArrayZipType_", "zlib");
		cJSON_AddNumberToObject(dat, "_ArrayZipSize_", totalbytes / (hdr.bitpix >> 3));

		ret = zmat_run(totalbytes, im, &compressedbytes, (unsigned char **)&compressed, zmZlib, &status, -opts.gzLevel);

		if (!ret) {
			ret = zmat_run(compressedbytes, compressed, &totalbytes, (unsigned char **)&buf, zmBase64, &status, 1);
			cJSON_AddStringToObject(dat, "_ArrayZipData_", (const char *)buf);
		} else {
			printError("Failed to compress data stream, error code=%d, status code=%d\n", ret, status);
			free(compressed);
			cJSON_Delete(root);
			return EXIT_FAILURE;
		}
		if (compressed)
			free(compressed);
	} else {
		cJSON_AddStringToObject(dat, "_ArrayZipType_", "base64");
		cJSON_AddNumberToObject(dat, "_ArrayZipSize_", totalbytes / (hdr.bitpix >> 3));
		buf = base64_encode(im, totalbytes, &compressedbytes);
		cJSON_AddStringToObject(dat, "_ArrayZipData_", (const char *)buf);
	}
#else
	cJSON_AddStringToObject(dat, "_ArrayZipType_", "base64");
	cJSON_AddNumberToObject(dat, "_ArrayZipSize_", totalbytes / (hdr.bitpix >> 3));
	buf = base64_encode(im, totalbytes, &compressedbytes);
	cJSON_AddStringToObject(dat, "_ArrayZipData_", (const char *)buf);
#endif
	if (buf)
		free(buf);

	/* now save JSON to file */
	jsonstr = cJSON_Print(root);
	cJSON_Delete(root);
	if (jsonstr == NULL) {
		printMessage("Error: error when converting to JNIfTI\n");
		return EXIT_FAILURE;
	}

	fp = fopen(fname, "wt");
	if (fp == NULL) {
		printMessage("Error: error when writing to JNIfTI file\n");
		free(jsonstr);
		return EXIT_FAILURE;
	}
	bool isWriteOK = (fprintf(fp, "%s\n", jsonstr) >= 0);
	isWriteOK = (fclose(fp) == 0) && isWriteOK;
	free(jsonstr);
	if (!isWriteOK) {
		printMessage("Error: error when writing to JNIfTI file\n");
		remove(fname);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
} // nii_savejnii()
#endif // #ifdef myEnableJNIFTI

int nii_saveForeign(char *niiFilename, struct nifti_1_header hdr, unsigned char *im, struct TDCMopts opts, struct TDICOMdata d, struct TDTI4D *dti4D, int numDTI) {
	if (opts.saveFormat == kSaveFormatMGH)
		return nii_saveMGH(niiFilename, hdr, im, opts, d, dti4D, numDTI);
#ifdef myEnableJNIFTI
	else if (opts.saveFormat == kSaveFormatJNII || opts.saveFormat == kSaveFormatBNII)
		return nii_savejnii(niiFilename, hdr, im, opts, d, dti4D, numDTI);
#endif
	return nii_saveNRRD(niiFilename, hdr, im, opts, d, dti4D, numDTI);
} // nii_saveForeign()

#endif

void removeSclSlopeInter(struct nifti_1_header *hdr, unsigned char *img) {
	// NRRD does not have scl_slope scl_inter. Adjust data if possible
	//  https://discourse.slicer.org/t/preserve-image-rescale-and-slope-when-saving-in-nrrd-file/13357
	if (isSameFloat(hdr->scl_inter, 0.0) && isSameFloat(hdr->scl_slope, 1.0))
		return;
	if ((!isSameFloat(fmod(hdr->scl_inter, 1.0f), 0.0)) || (!isSameFloat(fmod(hdr->scl_slope, 1.0f), 0.0)))
		return;
	int nVox = 1;
	for (int i = 1; i < 8; i++)
		if (hdr->dim[i] > 1)
			nVox = nVox * hdr->dim[i];
	if (hdr->datatype == DT_INT16) {
		int16_t *img16 = (int16_t *)img;
		int16_t mn, mx;
		mn = img16[0];
		mx = mn;
		for (int i = 0; i < nVox; i++) {
			mn = min(mn, img16[i]);
			mx = max(mx, img16[i]);
		}
		float v = (mn * hdr->scl_slope) + hdr->scl_inter;
		if ((v < -32768) || (v > 32767))
			return;
		v = (mx * hdr->scl_slope) + hdr->scl_inter;
		if ((v < -32768) || (v > 32767))
			return;
		for (int i = 0; i < nVox; i++)
			img16[i] = round((img16[i] * hdr->scl_slope) + hdr->scl_inter);
		hdr->scl_slope = 1.0;
		hdr->scl_inter = 0.0;
		return;
	}
	if (hdr->datatype == DT_UINT16) {
		uint16_t *img16 = (uint16_t *)img;
		uint16_t mn, mx;
		mn = img16[0];
		mx = mn;
		for (int i = 0; i < nVox; i++) {
			mn = min(mn, img16[i]);
			mx = max(mx, img16[i]);
		}
		float v = (mn * hdr->scl_slope) + hdr->scl_inter;
		if ((v < 0) || (v > 65535))
			return;
		v = (mx * hdr->scl_slope) + hdr->scl_inter;
		if ((v < 0) || (v > 65535))
			return;
		for (int i = 0; i < nVox; i++)
			img16[i] = round((img16[i] * hdr->scl_slope) + hdr->scl_inter);
		hdr->scl_slope = 1.0;
		hdr->scl_inter = 0.0;
		return;
	}
	// printWarning("NRRD unable to record scl_slope/scl_inter %g/%g\n", hdr->scl_slope, hdr->scl_inter);
}

unsigned char *nii_sclToFloat32(unsigned char *img, struct nifti_1_header *hdr, int isVerbose) {
	// MGH has no scl_slope scl_inter and NRRD readers ignore oldmin/oldmax:
	//  store scaled integers that removeSclSlopeInter() could not fold as float
	if (isSameFloat(hdr->scl_inter, 0.0) && isSameFloat(hdr->scl_slope, 1.0))
		return img;
	if ((hdr->datatype != DT_UINT8) && (hdr->datatype != DT_INT8) && (hdr->datatype != DT_INT16) && (hdr->datatype != DT_UINT16) && (hdr->datatype != DT_INT32) && (hdr->datatype != DT_UINT32))
		return img; // float data or RGB
	size_t nVox = 1;
	for (int i = 1; i < 8; i++)
		if (hdr->dim[i] > 1)
			nVox = nVox * hdr->dim[i];
	float *imOut32 = (float *)malloc(nVox * sizeof(float));
	if (imOut32 == NULL)
		return img;
	float slope = hdr->scl_slope;
	float inter = hdr->scl_inter;
	if (hdr->datatype == DT_UINT8) {
		uint8_t *in = (uint8_t *)img;
		for (size_t i = 0; i < nVox; i++)
			imOut32[i] = (in[i] * slope) + inter;
	} else if (hdr->datatype == DT_INT8) {
		int8_t *in = (int8_t *)img;
		for (size_t i = 0; i < nVox; i++)
			imOut32[i] = (in[i] * slope) + inter;
	} else if (hdr->datatype == DT_INT16) {
		int16_t *in = (int16_t *)img;
		for (size_t i = 0; i < nVox; i++)
			imOut32[i] = (in[i] * slope) + inter;
	} else if (hdr->datatype == DT_UINT16) {
		uint16_t *in = (uint16_t *)img;
		for (size_t i = 0; i < nVox; i++)
			imOut32[i] = (in[i] * slope) + inter;
	} else if (hdr->datatype == DT_INT32) {
		int32_t *in = (int32_t *)img;
		for (size_t i = 0; i < nVox; i++)
			imOut32[i] = (in[i] * slope) + inter;
	} else {
		uint32_t *in = (uint32_t *)img;
		for (size_t i = 0; i < nVox; i++)
			imOut32[i] = (in[i] * slope) + inter;
	}
	free(img);
	hdr->scl_slope = 1.0;
	hdr->scl_inter = 0.0;
	hdr->datatype = DT_FLOAT32;
	hdr->bitpix = 32;
	if (isVerbose)
		printMessage("Converted scaled integers to float32 (slope %g intercept %g)\n", slope, inter);
	return (unsigned char *)imOut32;
} // nii_sclToFloat32()

int nii_saveNII(char *niiFilename, struct nifti_1_header hdr, unsigned char *im, struct TDCMopts opts, struct TDICOMdata d, const char *hdrExt = NULL) {
#ifdef USING_R
	ImageList *images = (ImageList *)opts.imageList;
	if (opts.isImageInMemory) {
		hdr.vox_offset = 352;
		// Extract the basename from the full file path
		char *start = niiFilename + strlen(niiFilename);
		while (start >= niiFilename && *start != '/' && *start != kPathSeparator)
			start--;
		std::string name(++start);
		nifti_image *image = nifti_convert_nhdr2nim(hdr, niiFilename);
		if (image == NULL)
			return EXIT_FAILURE;
		image->data = (void *)im;
		images->append(image, name);
		// A copy of "image" has been made, so free all aspects of it except the data (which is owned by the caller)
		free(image->fname);
		free(image->iname);
		nifti_free_extensions(image);
		free(image);
		return EXIT_SUCCESS;
	}
#else
	if (opts.isOnlyBIDS)
		return EXIT_SUCCESS;
	if (opts.saveFormat != kSaveFormatNIfTI) {
		struct TDTI4D *dti4D = (struct TDTI4D *)malloc(sizeof(struct TDTI4D));
		int ret = nii_saveForeign(niiFilename, hdr, im, opts, d, dti4D, 0);
		free(dti4D);
		return ret;
	}
#endif
	hdr.vox_offset = 352;
	size_t imgsz = nii_ImgBytes(hdr);
	if (imgsz < 1) {
		printMessage("Error: Image size is zero bytes %s\n", niiFilename);
		return EXIT_FAILURE;
	}
	// Bytes written between the 348-byte header and the image. Normally the
	// 4-byte "no extension" terminator; when hdrExt is supplied (NIfTI-MRS
	// ecode 44) it carries the JSON header extension. extBlockLen==4 with all
	// zeros reproduces the historic output byte-for-byte, so every non-MRS call
	// (hdrExt==NULL) is unchanged. esize/ecode follow the file byte order so the
	// extension is valid even with --big-endian output.
	unsigned char extPad4[4] = {0, 0, 0, 0};
	unsigned char *extBlock = extPad4;
	size_t extBlockLen = 4;
	unsigned char *extAlloc = NULL;
	if (hdrExt != NULL) {
		size_t jlen = strlen(hdrExt);
		// Compute esize in the size_t domain, then guard before the int32 cast:
		// NIfTI's `esize` is a signed int32, so a pathologically large extension
		// (e.g. a huge OriginalFile list) must not wrap the cast and under-allocate
		// the calloc/memcpy below. Normal MRS JSON is a few KB; this only trips on
		// hostile/degenerate input.
		size_t esizeSz = (8 + jlen + 15) & ~((size_t)15); // round up to multiple of 16
		if (esizeSz < 16)
			esizeSz = 16;
		if (esizeSz > (size_t)INT_MAX) {
			// Degrade to a plain NIfTI (the sidecar still carries the metadata)
			// rather than corrupt memory.
			printWarning("MRS header extension too large (%zu bytes); writing plain NIfTI\n", esizeSz);
		} else {
			int esize = (int)esizeSz;
			extAlloc = (unsigned char *)calloc(esizeSz + 4, 1);
			if (extAlloc == NULL)
				return EXIT_FAILURE;
			extAlloc[0] = 1; // extender flag: extension present
			int32_t es = esize, ec = 44;
			if (!opts.isSaveNativeEndian) {
				nifti_swap_4bytes(1, &es);
				nifti_swap_4bytes(1, &ec);
			}
			memcpy(extAlloc + 4, &es, 4);
			memcpy(extAlloc + 8, &ec, 4);
			memcpy(extAlloc + 12, hdrExt, jlen); // trailing bytes already zero (calloc)
			extBlock = extAlloc;
			extBlockLen = esizeSz + 4;
			hdr.vox_offset = 352 + esize;
			// NIfTI-MRS magic: intent_name must be "mrs_v<major>_<minor>" or the
			// validator rejects the file. ponytail: bump if the standard version changes.
			strcpy(hdr.intent_name, "mrs_v0_11");
		}
	}
#ifndef myDisableGzSizeLimits
	// see https://github.com/rordenlab/dcm2niix/issues/124
	uint64_t kMaxPigz = 4294967264;
// https://stackoverflow.com/questions/5272825/detecting-64bit-compile-in-c
#ifndef UINTPTR_MAX
	uint64_t kMaxGz = 2147483647;
#elif UINTPTR_MAX == 0xffffffff
	uint64_t kMaxGz = 2147483647;
#elif UINTPTR_MAX == 0xffffffffffffffff
	uint64_t kMaxGz = kMaxPigz;
#else
	compiler error : unable to determine is 32 or 64 bit
#endif
#ifdef myEnableZSTD
	if (opts.isZStd) {
		if (!opts.isSaveNativeEndian)
			swapEndian(&hdr, im, true); // byte-swap endian (e.g. little->big)
		char fname[2048] = {""};
		strcpy(fname, niiFilename);
		strcat(fname, ".nii.zst");
		unsigned long hdrPadBytes = sizeof(hdr) + extBlockLen; // 348 byte header + extension (or 4-byte terminator)
		size_t srcLen = hdrPadBytes + imgsz;
		unsigned char *pSrc = (unsigned char *)malloc(srcLen);
		if (!pSrc) {
			free(extAlloc);
			if (!opts.isSaveNativeEndian)
				swapEndian(&hdr, im, false); // restore caller's buffer
			return EXIT_FAILURE;
		}
		// write header + extension block
		memcpy(pSrc, &hdr, sizeof(hdr));
		memcpy(pSrc + sizeof(hdr), extBlock, extBlockLen);
		free(extAlloc); // consumed
		extAlloc = NULL;
		// write image data
		memcpy(pSrc + hdrPadBytes, im, imgsz);
		size_t cmpBound = ZSTD_compressBound(srcLen);
		unsigned char *pCmp = (unsigned char *)malloc(cmpBound);
		if (!pCmp) {
			free(pSrc);
			if (!opts.isSaveNativeEndian)
				swapEndian(&hdr, im, false); // restore caller's buffer
			return EXIT_FAILURE;
		}
		int zLevel = 3; // zstd default
		if ((opts.gzLevel > 0) && (opts.gzLevel <= 22))
			zLevel = opts.gzLevel;
		size_t cmpLen = ZSTD_compress(pCmp, cmpBound, pSrc, srcLen, zLevel);
		free(pSrc);
		if (ZSTD_isError(cmpLen)) {
			printError("Zstd compression failed: %s\n", ZSTD_getErrorName(cmpLen));
			free(pCmp);
			if (!opts.isSaveNativeEndian)
				swapEndian(&hdr, im, false); // restore caller's buffer
			return EXIT_FAILURE;
		}
		FILE *fp = fopen(fname, "wb");
		if (!fp) {
			free(pCmp);
			if (!opts.isSaveNativeEndian)
				swapEndian(&hdr, im, false); // restore caller's buffer
			return EXIT_FAILURE;
		}
		size_t zWrit = fwrite(pCmp, 1, cmpLen, fp);
		int zCloseErr = (fclose(fp) != 0);
		free(pCmp);
		if (!opts.isSaveNativeEndian)
			swapEndian(&hdr, im, false); // unbyte-swap endian (e.g. big->little)
		if (zWrit != cmpLen || zCloseErr) {
			printError("Unable to write %s (disk full?)\n", fname);
			remove(fname); // do not leave a truncated .nii.zst that looks valid
			return EXIT_FAILURE;
		}
		return EXIT_SUCCESS;
	}
#endif
#ifndef myDisableZLib
	if ((opts.isGz) && (strlen(opts.pigzname) < 1) && ((imgsz + hdr.vox_offset) >= kMaxGz)) { // use internal compressor
		printWarning("Saving uncompressed data: internal compressor unable to process such large files.\n");
		if ((imgsz + hdr.vox_offset) < kMaxPigz)
			printWarning(" Hint: using external compressor (pigz) should help.\n");
	} else if ((opts.isGz) && (strlen(opts.pigzname) < 1) && ((imgsz + hdr.vox_offset) < kMaxGz)) { // use internal compressor
		if (!opts.isSaveNativeEndian)
			swapEndian(&hdr, im, true); // byte-swap endian (e.g. little->big)
		int gzret;
		if (extAlloc == NULL) {
			gzret = writeNiiGz(niiFilename, hdr, im, imgsz, opts.gzLevel, false);
		} else {
			// writeNiiGz only emits the header itself when !isSkipHeader; with an
			// extension we assemble header+extension+image and hand it the whole
			// buffer. writeNiiGz never frees its src_buffer, so we own `full`.
			size_t total = sizeof(hdr) + extBlockLen + imgsz;
			unsigned char *full = (unsigned char *)malloc(total);
			if (full == NULL) {
				free(extAlloc);
				if (!opts.isSaveNativeEndian)
					swapEndian(&hdr, im, false);
				return EXIT_FAILURE;
			}
			memcpy(full, &hdr, sizeof(hdr));
			memcpy(full + sizeof(hdr), extBlock, extBlockLen);
			memcpy(full + sizeof(hdr) + extBlockLen, im, imgsz);
			free(extAlloc); // consumed
			extAlloc = NULL;
			char gzname[2048] = "";
			strcpy(gzname, niiFilename);
			strcat(gzname, ".nii.gz");
			gzret = writeNiiGz(gzname, hdr, full, total, opts.gzLevel, true); // isSkipHeader
			free(full);
		}
		if (!opts.isSaveNativeEndian)
			swapEndian(&hdr, im, false); // unbyte-swap endian (e.g. big->little)
		if (gzret != EXIT_SUCCESS)
			return EXIT_FAILURE;
#ifdef USING_R
		images->appendPath(std::string(niiFilename) + ".nii.gz");
#endif
		return EXIT_SUCCESS;
	}
#endif
#endif
	char fname[2048] = {""};
	strcpy(fname, niiFilename);
	strcat(fname, ".nii");
#if defined(_WIN64) || defined(_WIN32)
	if ((opts.isGz) && (opts.isPipedGz))
		printWarning("The 'optimal' piped gz is only available for Unix\n");
#else // if windows else Unix
	if ((opts.isGz) && (opts.isPipedGz) && (strlen(opts.pigzname) > 0)) {
		// piped gz
		if (opts.isVerbose)
			printMessage(" Optimal piped gz will fail if pigz version < 2.3.4.\n");
		char command[768];
		strcpy(command, "\"");
		strcat(command, opts.pigzname);
		if ((opts.gzLevel > 0) && (opts.gzLevel < 12)) {
			char newstr[256];
			snprintf(newstr, 256, "\" --no-time -n -f -%d > \"", opts.gzLevel);
			// 749 snprintf(newstr, 256, "\" -n -f -%d > '", opts.gzLevel);
			strcat(command, newstr);
		} else
			strcat(command, "\" --no-time -n -f > \""); // current versions of pigz (2.3) built on Windows can hang if the filename is included, presumably because it is not finding the path characters ':\'
		// 749 strcat(command, "\" -n -f > '"); //current versions of pigz (2.3) built on Windows can hang if the filename is included, presumably because it is not finding the path characters ':\'
		strcat(command, fname);
		// issue749 single not double quotes so $ character does not cause issues
		// 749 strcat(command, ".gz'"); //add quotes in case spaces in filename 'pigz "c:\my dir\img.nii"'
		strcat(command, ".gz\""); // add quotes in case spaces in filename 'pigz "c:\my dir\img.nii"'
		if (opts.isVerbose)
			printMessage("Compress: %s\n", command);
		FILE *pigzPipe;
		if ((pigzPipe = popen(command, "w")) == NULL) {
			printError("Unable to open pigz pipe\n");
			free(extAlloc);
			return EXIT_FAILURE;
		}
		if (!opts.isSaveNativeEndian)
			swapEndian(&hdr, im, true); // byte-swap endian (e.g. little->big)
		size_t pHdrW = fwrite(&hdr, sizeof(hdr), 1, pigzPipe);
		size_t pExt = fwrite(extBlock, extBlockLen, 1, pigzPipe); // 4-byte terminator, or NIfTI-MRS extension
		size_t pImg = fwrite(&im[0], imgsz, 1, pigzPipe);
		int pigzStatus = pclose(pigzPipe); // nonzero = pigz failed (e.g. disk full)
		free(extAlloc); // consumed
		extAlloc = NULL;
		if (!opts.isSaveNativeEndian)
			swapEndian(&hdr, im, false); // unbyte-swap endian (e.g. big->little)
		if (pHdrW != 1 || pExt != 1 || pImg != 1 || pigzStatus != 0) {
			printError("Unable to write %s via pigz pipe\n", fname);
			char gzname[2056] = "";
			snprintf(gzname, sizeof(gzname), "%s.gz", fname);
			remove(gzname); // do not leave a truncated .nii.gz that looks valid
			return EXIT_FAILURE;
		}
		return EXIT_SUCCESS;
	}
#endif

#ifndef USING_DCM2NIIXFSWRAPPER
	FILE *fp = fopen(fname, "wb");
	if (!fp) {
		free(extAlloc);
		return EXIT_FAILURE;
	}
	if (!opts.isSaveNativeEndian)
		swapEndian(&hdr, im, true); // byte-swap endian (e.g. little->big)
	size_t wHdr = fwrite(&hdr, sizeof(hdr), 1, fp);
	size_t wExt = fwrite(extBlock, extBlockLen, 1, fp); // 4-byte terminator, or NIfTI-MRS extension
	size_t wImg = fwrite(&im[0], imgsz, 1, fp);
	int rawCloseErr = (fclose(fp) != 0);
	free(extAlloc); // consumed
	extAlloc = NULL;

	if (!opts.isSaveNativeEndian)
		swapEndian(&hdr, im, false); // unbyte-swap endian (e.g. big->little)
	// fail closed on a short write or close error (e.g. disk full) so a caller
	// does not emit a sidecar next to a truncated .nii.
	if (wHdr != 1 || wExt != 1 || wImg != 1 || rawCloseErr) {
		printError("Unable to write %s (disk full?)\n", fname);
		remove(fname); // do not leave a truncated .nii that looks valid
		return EXIT_FAILURE;
	}
#endif
	free(extAlloc); // NULL-safe: already freed above unless the raw block was compiled out (FS wrapper)
	extAlloc = NULL;

#ifdef USING_R
	images->appendPath(fname);
#else
	if ((opts.isGz) && (strlen(opts.pigzname) > 0)) {
#ifndef myDisableGzSizeLimits
		if ((imgsz + hdr.vox_offset) > kMaxPigz) {
			printWarning("Saving uncompressed data: image too large for pigz.\n");
			return EXIT_SUCCESS;
		}
#endif
		return pigz_File(fname, opts, imgsz);
	}
#endif
	return EXIT_SUCCESS;
} // nii_saveNII()

int nii_saveNIIx(char *niiFilename, struct nifti_1_header hdr, unsigned char *im, struct TDCMopts opts) {
	struct TDICOMdata dcm = clear_dicom_data();
	return nii_saveNII(niiFilename, hdr, im, opts, dcm);
}

int nii_saveNII3D(char *niiFilename, struct nifti_1_header hdr, unsigned char *im, struct TDCMopts opts, struct TDICOMdata d) {
	// save 4D series as sequence of 3D volumes
	struct nifti_1_header hdr1 = hdr;
	int nVol = 1;
	for (int i = 4; i < 8; i++) {
		if (hdr.dim[i] > 1)
			nVol = nVol * hdr.dim[i];
		hdr1.dim[i] = 0;
	}
	hdr1.dim[0] = 3; // save as 3D file
	size_t imgsz = nii_ImgBytes(hdr1);
	size_t pos = 0;
	char fname[2048] = {""};
	char zeroPad[PATH_MAX] = {""};
	double fnVol = nVol;
	int zeroPadLen = (1 + log10(fnVol));
	snprintf(zeroPad, PATH_MAX, "%%s_%%0%dd", zeroPadLen);
	for (int i = 1; i <= nVol; i++) {
		snprintf(fname, 2048, zeroPad, niiFilename, i);
		if (nii_saveNII(fname, hdr1, (unsigned char *)&im[pos], opts, d) == EXIT_FAILURE)
			return EXIT_FAILURE;
		pos += imgsz;
	}
	return EXIT_SUCCESS;
} // nii_saveNII3D()

void nii_storeIntegerScaleFactor(int scale, struct nifti_1_header *hdr) {
	// appends NIfTI header description field with " isN" where N is integer scaling
	char newstr[256];
	snprintf(newstr, 256, " is%d", scale);
	if ((strlen(newstr) + strlen(hdr->descrip)) < 80)
		strcat(hdr->descrip, newstr);
}

int int12toint16(int U12) {
	return (short)(U12 & 0xFFF) - ((U12 & 0x800) << 1);
}

void nii_mask12bit(unsigned char *img, struct nifti_1_header *hdr, bool isSigned) {
	// https://github.com/rordenlab/dcm2niix/issues/251
	if (hdr->datatype != DT_INT16)
		return;
	int dim3to7 = 1;
	for (int i = 3; i < 8; i++)
		if (hdr->dim[i] > 1)
			dim3to7 = dim3to7 * hdr->dim[i];
	int nVox = hdr->dim[1] * hdr->dim[2] * dim3to7;
	if (nVox < 1)
		return;
	int16_t *img16 = (int16_t *)img;
	// issue 688
	if (isSigned) {
		for (int i = 0; i < nVox; i++)
			img16[i] = int12toint16(img16[i]); // signed 12 bit data ranges from 0..4095, any other values are overflow

	} else {
		for (int i = 0; i < nVox; i++)
			img16[i] = img16[i] & 4095; // 12 bit data ranges from 0..4095, any other values are overflow
	}
}

unsigned char *nii_uint16toFloat32(unsigned char *img, struct nifti_1_header *hdr, int isVerbose) {
	if (hdr->datatype != DT_UINT16)
		return img;
	int dim3to7 = 1;
	for (int i = 3; i < 8; i++)
		if (hdr->dim[i] > 1)
			dim3to7 = dim3to7 * hdr->dim[i];
	int nVox = hdr->dim[1] * hdr->dim[2] * dim3to7;
	if (nVox < 1)
		return img;
	unsigned short *img16 = (unsigned short *)img;
	unsigned char *imOut = (unsigned char *)malloc(nVox * 4); // *4 as 32-bits per voxel, sizeof(float) )
	float *imOut32 = (float *)imOut;
	for (int i = 0; i < nVox; i++)
		imOut32[i] = (hdr->scl_slope * img16[i]) + hdr->scl_inter;
	free(img);
	hdr->scl_slope = 1.0;
	hdr->scl_inter = 1.0;
	hdr->datatype = DT_FLOAT32;
	hdr->bitpix = 32;
	if (isVerbose)
		printMessage("Converted uint16 to float32\n");
	return imOut;
} // nii_uint16toFloat32()

void nii_scale16bitSigned(unsigned char *img, struct nifti_1_header *hdr, int isVerbose) {
	// lossless scaling of INT16 data: e.g. input with range -100...3200 and scl_slope=1
	//  will be stored as -1000...32000 with scl_slope 0.1
	if (hdr->datatype != DT_INT16)
		return;
	int dim3to7 = 1;
	for (int i = 3; i < 8; i++)
		if (hdr->dim[i] > 1)
			dim3to7 = dim3to7 * hdr->dim[i];
	int nVox = hdr->dim[1] * hdr->dim[2] * dim3to7;
	if (nVox < 1)
		return;
	int16_t *img16 = (int16_t *)img;
	int16_t max16 = img16[0];
	int16_t min16 = max16;
	for (int i = 0; i < nVox; i++) {
		if (img16[i] < min16)
			min16 = img16[i];
		if (img16[i] > max16)
			max16 = img16[i];
	}
	int kMx = 32000; // actually 32767 - maybe a bit of padding for interpolation ringing
	int scale = kMx / (int)max16;
	if (abs(min16) > max16)
		scale = kMx / (int)abs(min16);
	if (scale < 2) {
		if (isVerbose)
			printMessage("Sufficient 16-bit range: raw %d..%d\n", min16, max16);
		return; // already uses dynamic range
	}
	hdr->scl_slope = hdr->scl_slope / scale;
	for (int i = 0; i < nVox; i++)
		img16[i] = img16[i] * scale;
	printMessage("Maximizing 16-bit range: raw %d..%d is%d\n", min16, max16, scale);
	nii_storeIntegerScaleFactor(scale, hdr);
}

void nii_scale16bitUnsigned(unsigned char *img, struct nifti_1_header *hdr, int isVerbose) {
	// lossless scaling of UINT16 data: e.g. input with range 0...3200 and scl_slope=1
	//  will be stored as 0...64000 with scl_slope 0.05
	if (hdr->datatype != DT_UINT16)
		return;
	int dim3to7 = 1;
	for (int i = 3; i < 8; i++)
		if (hdr->dim[i] > 1)
			dim3to7 = dim3to7 * hdr->dim[i];
	int nVox = hdr->dim[1] * hdr->dim[2] * dim3to7;
	if (nVox < 1)
		return;
	uint16_t *img16 = (uint16_t *)img;
	uint16_t max16 = img16[0];
	for (int i = 0; i < nVox; i++)
		if (img16[i] > max16)
			max16 = img16[i];
	int kMx = 64000; // actually 65535 - maybe a bit of padding for interpolation ringing
	int scale = kMx / (int)max16;
	if (scale < 2) {
		if (isVerbose > 0)
			printMessage("Sufficient unsigned 16-bit range: raw max %d\n", max16);
		return; // already uses dynamic range
	}
	hdr->scl_slope = hdr->scl_slope / scale;
	for (int i = 0; i < nVox; i++)
		img16[i] = img16[i] * scale;
	printMessage("Maximizing 16-bit range: raw max %d is%d\n", max16, scale);
	nii_storeIntegerScaleFactor(scale, hdr);
}

#define UINT16_TO_INT16_IF_LOSSLESS
#ifdef UINT16_TO_INT16_IF_LOSSLESS
void nii_check16bitUnsigned(unsigned char *img, struct nifti_1_header *hdr, int isVerbose) {
	// default NIfTI 16-bit is signed, set to unusual 16-bit unsigned if required...
	if (hdr->datatype != DT_UINT16)
		return;
	int dim3to7 = 1;
	for (int i = 3; i < 8; i++)
		if (hdr->dim[i] > 1)
			dim3to7 = dim3to7 * hdr->dim[i];
	int nVox = hdr->dim[1] * hdr->dim[2] * dim3to7;
	if (nVox < 1)
		return;
	unsigned short *img16 = (unsigned short *)img;
	unsigned short max16 = img16[0];
	// clock_t start = clock();
	for (int i = 0; i < nVox; i++)
		if (img16[i] > max16)
			max16 = img16[i];
	// printMessage("max16= %d vox=%d %fms\n",max16, nVox, ((double)(clock()-start))/1000);
	if (max16 > 32767) {
		if (isVerbose > 0)
			printMessage("Note: 16-bit UNSIGNED integer image. Some tools will convert to 32-bit.\n");
	} else {
		hdr->datatype = DT_INT16;
		printMessage("UINT16->INT16 Future release will change default. github.com/rordenlab/dcm2niix/issues/338\n");
	}
} // nii_check16bitUnsigned()
#else
void nii_check16bitUnsigned(unsigned char *img, struct nifti_1_header *hdr, int isVerbose) {
	if (hdr->datatype != DT_UINT16)
		return;
	if (isVerbose < 1)
		return;
	printMessage("Note: 16-bit UNSIGNED integer image. Some tools will convert to 32-bit.\n");
}
#endif

// void reportPos(struct TDICOMdata d1) {
//	printMessage("Instance\t%d\t0020,0032\t%g\t%g\t%g\n", d1.imageNum, d1.patientPosition[1],d1.patientPosition[2],d1.patientPosition[3]);
// }

int siemensCtKludge(int nConvert, struct TDCMsort dcmSort[], struct TDICOMdata dcmList[]) {
	// Siemens CT bug: when a user draws an open object graphics object onto a 2D slice this is appended as an additional image,
	// regardless of slice position. These images do not report number of positions in the volume, so we need tedious leg work to detect
	uint64_t indx0 = dcmSort[0].indx;
	if ((nConvert < 2) || (dcmList[indx0].manufacturer != kMANUFACTURER_SIEMENS) || (!isSameFloat(dcmList[indx0].TR, 0.0f)))
		return nConvert;
	float prevDx = 0.0;
	for (int i = 1; i < nConvert; i++) {
		float dx = intersliceDistance(dcmList[indx0], dcmList[dcmSort[i].indx]);
		if ((!isSameFloat(dx, 0.0f)) && (dx < prevDx)) {
			// for (int j = 1; j < nConvert; j++)
			//	reportPos(dcmList[dcmSort[j].indx]);
			printMessage("Slices skipped: image position not sequential, admonish your vendor (Siemens OOG?)\n");
			return i;
		}
		prevDx = dx;
	}
	return nConvert; // all images in sequential order
} // siemensCtKludge()

void adjustOriginForNegativeTilt(struct nifti_1_header *hdr, float shiftPxY) {
	if (hdr->sform_code > 0) {
		// Adjust the srow_* offsets using srow_y
		hdr->srow_x[3] -= shiftPxY * hdr->srow_y[0];
		hdr->srow_y[3] -= shiftPxY * hdr->srow_y[1];
		hdr->srow_z[3] -= shiftPxY * hdr->srow_y[2];
	}
	if (hdr->qform_code > 0) {
		// Adjust the quaternion offsets using quatern_* and pixdim
		mat44 mat = nifti_quatern_to_mat44(hdr->quatern_b, hdr->quatern_c, hdr->quatern_d,
										   hdr->qoffset_x, hdr->qoffset_y, hdr->qoffset_z,
										   hdr->pixdim[1], hdr->pixdim[2], hdr->pixdim[3], hdr->pixdim[0]);
		hdr->qoffset_x -= shiftPxY * mat.m[1][0];
		hdr->qoffset_y -= shiftPxY * mat.m[1][1];
		hdr->qoffset_z -= shiftPxY * mat.m[1][2];
	}
}

// Compute the angle (in degrees) between two 3D vectors
static float angle_between(float a[3], float b[3]) {
	float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
	float norm_a = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
	float norm_b = sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
	if (norm_a == 0.0f || norm_b == 0.0f)
		return 0.0f; // degenerate axis
	float cos_angle = dot / (norm_a * norm_b);
	if (cos_angle < -1.0f)
		cos_angle = -1.0f;
	if (cos_angle > 1.0f)
		cos_angle = 1.0f;
	return acosf(cos_angle) * (180.0f / M_PI);
}

float max_shear_degrees(const struct nifti_1_header *hdr) {
	if (!hdr)
		return 0.0f;
	// Extract 3x3 linear part of the sform matrix
	float A[3][3] = {
		{hdr->srow_x[0], hdr->srow_x[1], hdr->srow_x[2]}, // row 0
		{hdr->srow_y[0], hdr->srow_y[1], hdr->srow_y[2]}, // row 1
		{hdr->srow_z[0], hdr->srow_z[1], hdr->srow_z[2]}  // row 2
	};
	// Normalize axes
	float axes[3][3];
	for (int i = 0; i < 3; i++) {
		float len = sqrtf(A[0][i] * A[0][i] + A[1][i] * A[1][i] + A[2][i] * A[2][i]);
		if (len == 0.0f)
			len = 1.0f; // prevent divide-by-zero
		axes[0][i] = A[0][i] / len;
		axes[1][i] = A[1][i] / len;
		axes[2][i] = A[2][i] / len;
	}
	// Compute angle deviations from 90° between each pair of axes
	float max_dev = 0.0f;
	for (int i = 0; i < 2; i++) {
		for (int j = i + 1; j < 3; j++) {
			float a[3] = {axes[0][i], axes[1][i], axes[2][i]};
			float b[3] = {axes[0][j], axes[1][j], axes[2][j]};
			float angle = angle_between(a, b);
			float deviation = fabsf(angle - 90.0f);
			if (deviation > max_dev)
				max_dev = deviation;
		}
	}
	return max_dev;
}

void deshear_sform(struct nifti_1_header *hdr) {
	// Remove residual shear from the sform affine matrix by converting it
	// to a quaternion representation (which cannot encode shear) and back.
	// Updates both qform and sform fields in the NIfTI header accordingly.
	if (!hdr)
		return;
	// Load current sform matrix
	float shear = max_shear_degrees(hdr);
	if (isSameFloatGE(shear, 0.0)) {
		return;
	}
	printWarning("Correcting %g degree shear\n", shear);
	mat44 Q44;
	LOAD_MAT44(Q44,
			   hdr->srow_x[0], hdr->srow_x[1], hdr->srow_x[2], hdr->srow_x[3],
			   hdr->srow_y[0], hdr->srow_y[1], hdr->srow_y[2], hdr->srow_y[3],
			   hdr->srow_z[0], hdr->srow_z[1], hdr->srow_z[2], hdr->srow_z[3]);

	// Convert sform matrix to quaternion — discards shear
	float dx, dy, dz;
	nifti_mat44_to_quatern(Q44,
						   &hdr->quatern_b, &hdr->quatern_c, &hdr->quatern_d,
						   &hdr->qoffset_x, &hdr->qoffset_y, &hdr->qoffset_z,
						   &dx, &dy, &dz, &hdr->pixdim[0]);

	hdr->pixdim[1] = dx;
	hdr->pixdim[2] = dy;
	hdr->pixdim[3] = dz;

	// Reconstruct affine matrix from quaternion
	mat44 mat = nifti_quatern_to_mat44(
		hdr->quatern_b, hdr->quatern_c, hdr->quatern_d,
		hdr->qoffset_x, hdr->qoffset_y, hdr->qoffset_z,
		dx, dy, dz, hdr->pixdim[0]);

	// Store reconstructed matrix back into srow_x/y/z
	hdr->srow_x[0] = mat.m[0][0];
	hdr->srow_x[1] = mat.m[0][1];
	hdr->srow_x[2] = mat.m[0][2];
	hdr->srow_x[3] = mat.m[0][3];

	hdr->srow_y[0] = mat.m[1][0];
	hdr->srow_y[1] = mat.m[1][1];
	hdr->srow_y[2] = mat.m[1][2];
	hdr->srow_y[3] = mat.m[1][3];

	hdr->srow_z[0] = mat.m[2][0];
	hdr->srow_z[1] = mat.m[2][1];
	hdr->srow_z[2] = mat.m[2][2];
	hdr->srow_z[3] = mat.m[2][3];

	// Set codes to indicate both sform and qform are valid and matched
	hdr->qform_code = NIFTI_XFORM_SCANNER_ANAT;
	hdr->sform_code = NIFTI_XFORM_SCANNER_ANAT;
} // deshear_sform()

unsigned char *nii_saveNII3DtiltFloat32(char *niiFilename, struct nifti_1_header *hdr, unsigned char *im, struct TDCMopts opts, struct TDICOMdata d, float *sliceMMarray, float gantryTiltDeg, int manufacturer) {
	// correct for gantry tilt - http://www.mathworks.com/matlabcentral/fileexchange/24458-dicom-gantry-tilt-correction
	if (opts.isOnlyBIDS)
		return im;
	if (gantryTiltDeg == 0.0)
		return im;
	struct nifti_1_header hdrIn = *hdr;
	int nVox2DIn = hdrIn.dim[1] * hdrIn.dim[2];
	if ((nVox2DIn < 1) || (hdrIn.dim[0] != 3) || (hdrIn.dim[3] < 3))
		return im;
	if (hdrIn.datatype != DT_FLOAT32) {
		printMessage("Only able to correct gantry tilt for 16-bit integer or 32-bit float data with at least 3 slices.");
		return im;
	}
	printMessage("Gantry Tilt Correction is new: please validate conversions\n");
	float GNTtanPx = tan(gantryTiltDeg / (180 / M_PI)) / hdrIn.pixdim[2]; // tangent(degrees->radian)
// unintuitive step: reverse sign for negative gantry tilt, therefore -27deg == +27deg (why @!?#)
//  seen in http://www.mathworks.com/matlabcentral/fileexchange/28141-gantry-detector-tilt-correction/content/gantry2.m
//  also validated with actual data...
#ifndef newTilt
	if (manufacturer == kMANUFACTURER_PHILIPS) // see 'Manix' example from Osirix
		GNTtanPx = -GNTtanPx;
	else if ((manufacturer == kMANUFACTURER_SIEMENS) && (gantryTiltDeg > 0.0))
		GNTtanPx = -GNTtanPx;
	else if (manufacturer == kMANUFACTURER_GE)
		; // do nothing
	else if (gantryTiltDeg < 0.0)
		GNTtanPx = -GNTtanPx; // see Toshiba examples from John Muschelli
#endif						  // newTilt
	float *imIn32 = (float *)im;
	// create new output image: larger due to skew
	//  compute how many pixels slice must be extended due to skew
	int s = hdrIn.dim[3] - 1; // top slice
	float maxSliceMM = fabs(s * hdrIn.pixdim[3]);
	if (sliceMMarray != NULL)
		maxSliceMM = fabs(sliceMMarray[s]);
	int pxOffset = ceil(fabs(GNTtanPx * maxSliceMM));
	// printMessage("Tilt extends slice by %d pixels", pxOffset);
	hdr->dim[2] = hdr->dim[2] + pxOffset;
	// When there is negative tilt, the image origin must be adjusted for the padding that will be added.
	if (GNTtanPx < 0) {
		// printMessage("Adjusting origin for %d pixels padding (float)\n", pxOffset);
		adjustOriginForNegativeTilt(hdr, pxOffset);
	}
	int nVox2D = hdr->dim[1] * hdr->dim[2];
	unsigned char *imOut = (unsigned char *)malloc(nVox2D * hdrIn.dim[3] * 4); // *4 as 32-bits per voxel, sizeof(float) );
	float *imOut32 = (float *)imOut;
	// set surrounding voxels to padding (if present) or darkest observed value
	bool hasPixelPaddingValue = !isnan(d.pixelPaddingValue);
	float pixelPaddingValue;
	if (hasPixelPaddingValue) {
		pixelPaddingValue = d.pixelPaddingValue;
	} else {
		// Find darkest pixel value. Note that `hasPixelPaddingValue` remains false so that the darkest value
		// will not trigger nearest neighbor interpolation below when this value is found in the image.
		pixelPaddingValue = imIn32[0];
		for (int v = 0; v < (nVox2DIn * hdrIn.dim[3]); v++)
			if (imIn32[v] < pixelPaddingValue)
				pixelPaddingValue = imIn32[v];
	}
	for (int v = 0; v < (nVox2D * hdrIn.dim[3]); v++)
		imOut32[v] = pixelPaddingValue;
	// copy skewed voxels
	for (int s = 0; s < hdrIn.dim[3]; s++) { // for each slice
		float sliceMM = s * hdrIn.pixdim[3];
		if (sliceMMarray != NULL)
			sliceMM = sliceMMarray[s]; // variable slice thicknesses
		// sliceMM -= mmMidZ; //adjust so tilt relative to middle slice
		if (GNTtanPx < 0)
			sliceMM -= maxSliceMM;
		float Offset = GNTtanPx * sliceMM;
		float fracHi = ceil(Offset) - Offset; // ceil not floor since rI=r-Offset not rI=r+Offset
		float fracLo = 1.0f - fracHi;
		for (int r = 0; r < hdr->dim[2]; r++) { // for each row of output
			float rI = (float)r - Offset;		// input row
			if ((rI >= 0.0) && (rI < hdrIn.dim[2])) {
				int rLo = floor(rI);
				int rHi = rLo + 1;
				if (rHi >= hdrIn.dim[2])
					rHi = rLo;
				rLo = (rLo * hdrIn.dim[1]) + (s * nVox2DIn);  // offset to start of row below
				rHi = (rHi * hdrIn.dim[1]) + (s * nVox2DIn);  // offset to start of row above
				int rOut = (r * hdrIn.dim[1]) + (s * nVox2D); // offset to output row
				for (int c = 0; c < hdrIn.dim[1]; c++) {	  // for each column
					float valLo = (float)imIn32[rLo + c];
					float valHi = (float)imIn32[rHi + c];
					if (hasPixelPaddingValue && (valLo == pixelPaddingValue || valHi == pixelPaddingValue)) {
						// https://github.com/rordenlab/dcm2niix/issues/262 - Use nearest neighbor interpolation
						// when at least one of the values is padding.
						imOut32[rOut + c] = fracHi >= 0.5 ? valHi : valLo;
					} else {
						imOut32[rOut + c] = round(valLo * fracLo + valHi * fracHi);
					}
				} // for c (each column)
			} // rI (input row) in range
		} // for r (each row)
	} // for s (each slice)*/
	free(im);
	if (sliceMMarray != NULL)
		return imOut; // we will save after correcting for variable slice thicknesses
	char niiFilenameTilt[2048] = {""};
	strcat(niiFilenameTilt, niiFilename);
	strcat(niiFilenameTilt, "_Tilt");
	deshear_sform(hdr);
	nii_saveNII3D(niiFilenameTilt, *hdr, imOut, opts, d);
	return imOut;
} // nii_saveNII3DtiltFloat32()

unsigned char *nii_saveNII3Dtilt(char *niiFilename, struct nifti_1_header *hdr, unsigned char *im, struct TDCMopts opts, struct TDICOMdata d, float *sliceMMarray, float gantryTiltDeg, int manufacturer) {
	// correct for gantry tilt - http://www.mathworks.com/matlabcentral/fileexchange/24458-dicom-gantry-tilt-correction
	if (opts.isOnlyBIDS)
		return im;
	if (gantryTiltDeg == 0.0)
		return im;
	struct nifti_1_header hdrIn = *hdr;
	int nVox2DIn = hdrIn.dim[1] * hdrIn.dim[2];
	if ((nVox2DIn < 1) || (hdrIn.dim[0] != 3) || (hdrIn.dim[3] < 3))
		return im;
	if (hdrIn.datatype == DT_FLOAT32)
		return nii_saveNII3DtiltFloat32(niiFilename, hdr, im, opts, d, sliceMMarray, gantryTiltDeg, manufacturer);
	if (hdrIn.datatype != DT_INT16) {
		printMessage("Only able to correct gantry tilt for 16-bit integer data with at least 3 slices.");
		return im;
	}
	printMessage("Gantry Tilt Correction is new: please validate conversions\n");
	float GNTtanPx = tan(gantryTiltDeg / (180 / M_PI)) / hdrIn.pixdim[2]; // tangent(degrees->radian)
// unintuitive step: reverse sign for negative gantry tilt, therefore -27deg == +27deg (why @!?#)
//  seen in http://www.mathworks.com/matlabcentral/fileexchange/28141-gantry-detector-tilt-correction/content/gantry2.m
//  also validated with actual data...
#ifndef newTilt
	if (manufacturer == kMANUFACTURER_PHILIPS) // see 'Manix' example from Osirix
		GNTtanPx = -GNTtanPx;
	else if ((manufacturer == kMANUFACTURER_SIEMENS) && (gantryTiltDeg > 0.0))
		GNTtanPx = -GNTtanPx;
	else if (manufacturer == kMANUFACTURER_GE)
		; // do nothing
	else if (gantryTiltDeg < 0.0)
		GNTtanPx = -GNTtanPx; // see Toshiba examples from John Muschelli
#endif						  // newTilt
	short *imIn16 = (short *)im;
	// create new output image: larger due to skew
	//  compute how many pixels slice must be extended due to skew
	int s = hdrIn.dim[3] - 1; // top slice
	float maxSliceMM = fabs(s * hdrIn.pixdim[3]);
	if (sliceMMarray != NULL)
		maxSliceMM = fabs(sliceMMarray[s]);
	int pxOffset = ceil(fabs(GNTtanPx * maxSliceMM));
	// printMessage("Tilt extends slice by %d pixels", pxOffset);
	hdr->dim[2] = hdr->dim[2] + pxOffset;

	// When there is negative tilt, the image origin must be adjusted for the padding that will be added.
	if (GNTtanPx < 0) {
		// printMessage("Adjusting origin for %d pixels padding (short)\n", pxOffset);
		adjustOriginForNegativeTilt(hdr, pxOffset);
	}
	int nVox2D = hdr->dim[1] * hdr->dim[2];
	unsigned char *imOut = (unsigned char *)malloc(nVox2D * hdrIn.dim[3] * 2); // *2 as 16-bits per voxel, sizeof( short) );
	short *imOut16 = (short *)imOut;
	// set surrounding voxels to padding (if present) or darkest observed value
	bool hasPixelPaddingValue = !isnan(d.pixelPaddingValue);
	short pixelPaddingValue;
	if (hasPixelPaddingValue) {
		pixelPaddingValue = (short)round(d.pixelPaddingValue);
	} else {
		// Find darkest pixel value. Note that `hasPixelPaddingValue` remains false so that the darkest value
		// will not trigger nearest neighbor interpolation below when this value is found in the image.
		pixelPaddingValue = imIn16[0];
		for (int v = 0; v < (nVox2DIn * hdrIn.dim[3]); v++)
			if (imIn16[v] < pixelPaddingValue)
				pixelPaddingValue = imIn16[v];
	}
	for (int v = 0; v < (nVox2D * hdrIn.dim[3]); v++)
		imOut16[v] = pixelPaddingValue;
	// copy skewed voxels
	int isSeg = d.modality == kMODALITY_SEG;
	for (int s = 0; s < hdrIn.dim[3]; s++) { // for each slice
		float sliceMM = s * hdrIn.pixdim[3];
		if (sliceMMarray != NULL)
			sliceMM = sliceMMarray[s]; // variable slice thicknesses
		// sliceMM -= mmMidZ; //adjust so tilt relative to middle slice
		if (GNTtanPx < 0)
			sliceMM -= maxSliceMM;
		float Offset = GNTtanPx * sliceMM;
		float fracHi = ceil(Offset) - Offset; // ceil not floor since rI=r-Offset not rI=r+Offset
		float fracLo = 1.0f - fracHi;
		for (int r = 0; r < hdr->dim[2]; r++) { // for each row of output
			float rI = (float)r - Offset;		// input row
			if ((rI >= 0.0) && (rI < hdrIn.dim[2])) {
				int rLo = floor(rI);
				int rHi = rLo + 1;
				if (rHi >= hdrIn.dim[2])
					rHi = rLo;
				rLo = (rLo * hdrIn.dim[1]) + (s * nVox2DIn);  // offset to start of row below
				rHi = (rHi * hdrIn.dim[1]) + (s * nVox2DIn);  // offset to start of row above
				int rOut = (r * hdrIn.dim[1]) + (s * nVox2D); // offset to output row
				for (int c = 0; c < hdrIn.dim[1]; c++) {	  // for each row
					short valLo = imIn16[rLo + c];
					short valHi = imIn16[rHi + c];
					if ((isSeg) || (hasPixelPaddingValue && (valLo == pixelPaddingValue || valHi == pixelPaddingValue))) {
						// https://github.com/rordenlab/dcm2niix/issues/262 - Use nearest neighbor interpolation
						// when at least one of the values is padding.
						imOut16[rOut + c] = fracHi >= 0.5 ? valHi : valLo;
					} else {
						imOut16[rOut + c] = round((((float)valLo) * fracLo) + ((float)valHi) * fracHi);
					}
				} // for c (each column)
			} // rI (input row) in range
		} // for r (each row)
	} // for s (each slice)*/
	free(im);
	if (sliceMMarray != NULL)
		return imOut; // we will save after correcting for variable slice thicknesses
	char niiFilenameTilt[2048] = {""};
	strcat(niiFilenameTilt, niiFilename);
	strcat(niiFilenameTilt, "_Tilt");
	deshear_sform(hdr);
	nii_saveNII3D(niiFilenameTilt, *hdr, imOut, opts, d);
	return imOut;
} // nii_saveNII3Dtilt()

// problem: changing pixdim[3] will introduce a shear in the presence of rotations.
// solution: convert to quaternion which can not preserve shear, then rebuild matrix
void set_slice_spacing_preserve_orientation(struct nifti_1_header *hdr, float dzNew) {
	if (!hdr || dzNew <= 0.0f)
		return;
	// Load original sform matrix
	mat44 Q44;
	LOAD_MAT44(Q44,
			   hdr->srow_x[0], hdr->srow_x[1], hdr->srow_x[2], hdr->srow_x[3],
			   hdr->srow_y[0], hdr->srow_y[1], hdr->srow_y[2], hdr->srow_y[3],
			   hdr->srow_z[0], hdr->srow_z[1], hdr->srow_z[2], hdr->srow_z[3]);
	// Convert to quaternion (removes shear)
	float dx, dy, dz;
	nifti_mat44_to_quatern(Q44,
						   &hdr->quatern_b, &hdr->quatern_c, &hdr->quatern_d,
						   &hdr->qoffset_x, &hdr->qoffset_y, &hdr->qoffset_z,
						   &dx, &dy, &dz, &hdr->pixdim[0]);
	// Update voxel dimensions
	hdr->pixdim[1] = dx;
	hdr->pixdim[2] = dy;
	hdr->pixdim[3] = dzNew;
	// Rebuild affine matrix from quaternion with new spacing
	mat44 mat = nifti_quatern_to_mat44(
		hdr->quatern_b, hdr->quatern_c, hdr->quatern_d,
		hdr->qoffset_x, hdr->qoffset_y, hdr->qoffset_z,
		hdr->pixdim[1], hdr->pixdim[2], hdr->pixdim[3], hdr->pixdim[0]);
	// Update sform
	hdr->srow_x[0] = mat.m[0][0];
	hdr->srow_x[1] = mat.m[0][1];
	hdr->srow_x[2] = mat.m[0][2];
	hdr->srow_x[3] = mat.m[0][3];
	hdr->srow_y[0] = mat.m[1][0];
	hdr->srow_y[1] = mat.m[1][1];
	hdr->srow_y[2] = mat.m[1][2];
	hdr->srow_y[3] = mat.m[1][3];
	hdr->srow_z[0] = mat.m[2][0];
	hdr->srow_z[1] = mat.m[2][1];
	hdr->srow_z[2] = mat.m[2][2];
	hdr->srow_z[3] = mat.m[2][3];
	// Set transform codes
	hdr->qform_code = NIFTI_XFORM_SCANNER_ANAT;
	hdr->sform_code = NIFTI_XFORM_SCANNER_ANAT;
}

int nii_saveNII3Deq(char *niiFilename, struct nifti_1_header hdr, unsigned char *im, struct TDCMopts opts, struct TDICOMdata d, float *sliceMMarray) {
	// convert image with unequal slice distances to equal slice distances
	// returns kEXIT_NOMINAL if not applicable, EXIT_FAILURE if unable to write
	// sliceMMarray = 0.0 3.0 6.0 12.0 22.0 <- ascending distance from first slice
	if (opts.isOnlyBIDS)
		return EXIT_SUCCESS;
	int nVox2D = hdr.dim[1] * hdr.dim[2];
	if ((nVox2D < 1) || (hdr.dim[0] != 3) || (hdr.dim[3] < 3))
		return kEXIT_NOMINAL;
	if ((hdr.datatype != DT_FLOAT32) && (hdr.datatype != DT_UINT8) && (hdr.datatype != DT_RGB24) && (hdr.datatype != DT_INT16)) {
		printMessage("Only able to make equidistant slices from 8,16,24-bit integer or 32-bit float image data.");
		return kEXIT_NOMINAL;
	}
	float mn = sliceMMarray[1] - sliceMMarray[0];
	int inSlices = hdr.dim[3];
	for (int i = 1; i < inSlices; i++) {
		float dx = sliceMMarray[i] - sliceMMarray[i - 1];
		if ((dx < mn) && (!isSameFloat(dx, 0.0))) // <- allow slice direction to reverse
			mn = sliceMMarray[i] - sliceMMarray[i - 1];
	}
	if (mn <= 0.0f) {
		printMessage("Unable to equalize slice distances: slice order not consistently ascending:\n");
		printMessage("dx=[0");
		for (int i = 1; i < inSlices; i++)
			printMessage(" %g", sliceMMarray[i - 1]);
		printMessage("]\n");
		printMessage(" Recompiling with '-DmyInstanceNumberOrderIsNotSpatial' might help.\n");
		return kEXIT_NOMINAL;
	}
	int outSlices = (int)ceil(sliceMMarray[inSlices - 1] / mn) + 1;
	if (outSlices > 2 * inSlices)
		outSlices = 2 * inSlices;
	if (outSlices < 3)
		return kEXIT_NOMINAL;
	mn = sliceMMarray[inSlices - 1] / (outSlices - 1);
	float *in32 = (float *)im;
	short *in16 = (short *)im;
	uint8_t *in8 = (uint8_t *)im;
	int bytesPerVoxel = 2;
	if (hdr.datatype == DT_FLOAT32)
		bytesPerVoxel = 4;
	else if (hdr.datatype == DT_UINT8)
		bytesPerVoxel = 1;
	else if (hdr.datatype == DT_RGB24) {
		bytesPerVoxel = 1;
		nVox2D *= 3;
	}
	size_t outBytes = (size_t)nVox2D * outSlices * bytesPerVoxel;
	uint8_t *out8 = (uint8_t *)malloc(outBytes);
	if (!out8)
		return EXIT_FAILURE;
	float *out32 = (float *)out8;
	short *out16 = (short *)out8;
	int isSeg = d.modality == kMODALITY_SEG;
#ifdef myForceNearestNeighborEq
	isSeg = true;
#endif
	for (int s = 0; s < outSlices; s++) {
		float out_mm = s * mn;
		// Find the closest two input slices
		int lowIdx = 0;
		while (lowIdx < inSlices - 2 && sliceMMarray[lowIdx + 1] < out_mm)
			lowIdx++;
		int hiIdx = lowIdx + 1;
		// Clamp to endpoints
		if (out_mm <= sliceMMarray[0]) {
			lowIdx = hiIdx = 0;
		} else if (out_mm >= sliceMMarray[inSlices - 1]) {
			lowIdx = hiIdx = inSlices - 1;
		}
		float lowWt = 1.0;
		float hiWt = 0.0;
		if (lowIdx != hiIdx) {
			float d = sliceMMarray[hiIdx] - sliceMMarray[lowIdx];
			float frac = (out_mm - sliceMMarray[lowIdx]) / d;
			lowWt = 1.0f - frac;
			hiWt = frac;
		}
		if (opts.isVerbose > 0)
			printf("out %d @ %.3f mm: %.1f%% slice %d, %.1f%% slice %d\n", s, out_mm, lowWt * 100.0f, lowIdx, hiWt * 100.0f, hiIdx);
		int lowVox = lowIdx * nVox2D;
		int hiVox = hiIdx * nVox2D;
		int outVox = s * nVox2D;
		if (isSeg) {
			// force nearest-neighbor: assign one weight to 1.0, the other to 0.0
			if (lowWt >= hiWt) {
				lowWt = 1.0f;
				hiWt = 0.0f;
			} else {
				lowWt = 0.0f;
				hiWt = 1.0f;
			}
		}
		if (hdr.datatype == DT_FLOAT32) {
			for (int v = 0; v < nVox2D; v++)
				out32[outVox + v] = (in32[lowVox + v] * lowWt) + (in32[hiVox + v] * hiWt);
		} else if ((hdr.datatype == DT_RGB24) || (hdr.datatype == DT_UINT8)) {
			for (int v = 0; v < nVox2D; v++)
				out8[outVox + v] = round(((float)in8[lowVox + v] * lowWt) + (float)in8[hiVox + v] * hiWt);
		} else {
			for (int v = 0; v < nVox2D; v++)
				out16[outVox + v] = round(((float)in16[lowVox + v] * lowWt) + (float)in16[hiVox + v] * hiWt);
		}
	}
	struct nifti_1_header hdrX = hdr;
	hdrX.dim[3] = outSlices;
	hdrX.pixdim[3] = mn;
	set_slice_spacing_preserve_orientation(&hdrX, mn);
	// Remove rounding errors that seem like shear to ITK
	deshear_sform(&hdrX);
	char niiFilenameEq[2048] = {""};
	strcat(niiFilenameEq, niiFilename);
	strcat(niiFilenameEq, "_Eq");
	const int returnCode = nii_saveNII3D(niiFilenameEq, hdrX, out8, opts, d);
	free(out8);
	return returnCode;
} // nii_saveNII3Deq()

float PhilipsPreciseVal(float lPV, float lRS, float lRI, float lSS) {
	if ((lRS * lSS) == 0) // avoid divide by zero
		return 0.0;
	else
		return (lPV * lRS + lRI) / (lRS * lSS);
}

void PhilipsPrecise(struct TDICOMdata *d, bool isPhilipsFloatNotDisplayScaling, struct nifti_1_header *h, int verbose) {
	if (d->manufacturer != kMANUFACTURER_PHILIPS)
		return; // not Philips
	if (d->isScaleVariesEnh)
		return; // issue363 rescaled before slice reordering
	/*
	if (!isSameFloatGE(0.0, d->RWVScale)) { //https://github.com/rordenlab/dcm2niix/issues/493
		h->scl_slope = d->RWVScale;
		h->scl_inter = d->RWVIntercept;
		printMessage("Using RWVSlope:RWVIntercept = %g:%g\n",d->RWVScale,d->RWVIntercept);
		printMessage(" Philips Scaling Values RS:RI:SS = %g:%g:%g (see PMC3998685)\n",d->intenScale,d->intenIntercept,d->intenScalePhilips);
		if (verbose == 0) return;
		printMessage("Potential Alternative Intensity Scalings\n");
		printMessage(" R = raw value, P = precise value, D = displayed value\n");
		printMessage(" RS = rescale slope, RI = rescale intercept, SS = scale slope\n");
		printMessage(" D = R * RS + RI , P = D/(RS * SS)\n");
		return;
	}*/
	if (d->intenScalePhilips == 0)
		return; // no Philips Precise
	// we will report calibrated "FP" values http://www.ncbi.nlm.nih.gov/pmc/articles/PMC3998685/
	float l0 = PhilipsPreciseVal(0, d->intenScale, d->intenIntercept, d->intenScalePhilips);
	float l1 = PhilipsPreciseVal(1, d->intenScale, d->intenIntercept, d->intenScalePhilips);
	float intenScaleP = d->intenScale;
	float intenInterceptP = d->intenIntercept;
	if (l0 != l1) {
		intenInterceptP = l0;
		intenScaleP = l1 - l0;
	}
	if (isSameFloat(d->intenIntercept, intenInterceptP) && isSameFloat(d->intenScale, intenScaleP))
		return; // same result for both methods: nothing to do or report!
	printMessage("Philips Scaling Values RS:RI:SS = %g:%g:%g (see PMC3998685)\n", d->intenScale, d->intenIntercept, d->intenScalePhilips);
	if (verbose > 0) {
		printMessage(" R = raw value, P = precise value, D = displayed value\n");
		printMessage(" RS = rescale slope, RI = rescale intercept, SS = scale slope\n");
		printMessage(" D = R * RS + RI; P = D/(RS * SS)\n");
		printMessage(" D scl_slope:scl_inter = %g:%g\n", d->intenScale, d->intenIntercept);
		printMessage(" P scl_slope:scl_inter = %g:%g\n", intenScaleP, intenInterceptP);
	}
	// #define myUsePhilipsPrecise
	if (isPhilipsFloatNotDisplayScaling) {
		if (verbose > 0)
			printMessage(" Using P values ('-p n ' for D values)\n");
		// to change DICOM:
		// d->intenScale = intenScaleP;
		// d->intenIntercept = intenInterceptP;
		// to change NIfTI
		h->scl_slope = intenScaleP;
		h->scl_inter = intenInterceptP;
		d->intenScalePhilips = 0; // so we never run this TWICE!
	} else if (verbose > 0)
		printMessage(" Using D values ('-p y ' for P values)\n");
} // PhilipsPrecise()

void smooth1D(int num, double *im) {
	if (num < 3)
		return;
	double *src = (double *)malloc(sizeof(double) * num);
	memcpy(&src[0], &im[0], num * sizeof(double)); // memcpy( dest, src, bytes)
	double frac = 0.25;
	for (int i = 1; i < (num - 1); i++)
		im[i] = (src[i - 1] * frac) + (src[i] * frac * 2) + (src[i + 1] * frac);
	free(src);
} // smooth1D()

int nii_saveCrop(char *niiFilename, struct nifti_1_header hdr, unsigned char *im, struct TDCMopts opts, struct TDICOMdata d) {
	// remove excess neck slices - assumes output of nii_setOrtho()
	// returns kEXIT_NOMINAL if not applicable, EXIT_FAILURE if unable to write
	if (opts.isOnlyBIDS)
		return EXIT_SUCCESS;
	int nVox2D = hdr.dim[1] * hdr.dim[2];
	if ((nVox2D < 1) || (fabs(hdr.pixdim[3]) < 0.001) || (hdr.dim[0] != 3) || (hdr.dim[3] < 128))
		return kEXIT_NOMINAL;
	if ((hdr.datatype != DT_INT16) && (hdr.datatype != DT_UINT16)) {
		printMessage("Only able to crop 16-bit volumes.");
		return kEXIT_NOMINAL;
	}
	short *im16 = (short *)im;
	unsigned short *imu16 = (unsigned short *)im;
	float kThresh = 0.09; // more than 9% of max brightness
	int ventralCrop = 0;
	// find max value for each slice
	int slices = hdr.dim[3];
	double *sliceSums = (double *)malloc(sizeof(double) * slices);
	double maxSliceVal = 0.0;
	for (int i = (slices - 1); i >= 0; i--) {
		sliceSums[i] = 0;
		int sliceStart = i * nVox2D;
		if (hdr.datatype == DT_UINT16)
			for (int j = 0; j < nVox2D; j++)
				sliceSums[i] += imu16[j + sliceStart];
		else
			for (int j = 0; j < nVox2D; j++)
				sliceSums[i] += im16[j + sliceStart];
		if (sliceSums[i] > maxSliceVal)
			maxSliceVal = sliceSums[i];
	}
	if (maxSliceVal <= 0) {
		free(sliceSums);
		return kEXIT_NOMINAL;
	}
	smooth1D(slices, sliceSums);
	for (int i = 0; i < slices; i++)
		sliceSums[i] = sliceSums[i] / maxSliceVal; // so brightest slice has value 1
	// dorsal crop: eliminate slices with more than 5% brightness
	int dorsalCrop;
	for (dorsalCrop = (slices - 1); dorsalCrop >= 1; dorsalCrop--)
		if (sliceSums[dorsalCrop - 1] > kThresh)
			break;
	if (dorsalCrop <= 1) {
		free(sliceSums);
		return kEXIT_NOMINAL;
	}
	const double kMaxDVmm = 169.0;
	ventralCrop = dorsalCrop - round(kMaxDVmm / hdr.pixdim[3]);
	if (ventralCrop < 0)
		ventralCrop = 0;
	// apply crop
	printMessage(" Cropping from slice %d to %d (of %d)\n", ventralCrop, dorsalCrop, slices);
	struct nifti_1_header hdrX = hdr;
	slices = dorsalCrop - ventralCrop + 1;
	hdrX.dim[3] = slices;
	// translate origin to account for missing slices
	hdrX.srow_x[3] += hdr.srow_x[2] * ventralCrop;
	hdrX.srow_y[3] += hdr.srow_y[2] * ventralCrop;
	hdrX.srow_z[3] += hdr.srow_z[2] * ventralCrop;
	// issue889 - also change origin for qform
	mat44 Q44;
	LOAD_MAT44(Q44,
			   hdrX.srow_x[0], hdrX.srow_x[1], hdrX.srow_x[2], hdrX.srow_x[3],
			   hdrX.srow_y[0], hdrX.srow_y[1], hdrX.srow_y[2], hdrX.srow_y[3],
			   hdrX.srow_z[0], hdrX.srow_z[1], hdrX.srow_z[2], hdrX.srow_z[3]);
	float dumdx, dumdy, dumdz;
	nifti_mat44_to_quatern(Q44, &hdrX.quatern_b, &hdrX.quatern_c, &hdrX.quatern_d, &hdrX.qoffset_x, &hdrX.qoffset_y, &hdrX.qoffset_z, &dumdx, &dumdy, &dumdz, &hdrX.pixdim[0]);

	// convert data
	unsigned char *imX;
	imX = (unsigned char *)malloc((nVox2D * slices) * 2); // sizeof( short) );
	short *imX16 = (short *)imX;
	for (int s = 0; s < slices; s++) {
		int sIn = s + ventralCrop;
		int sOut = s;
		sOut = sOut * nVox2D;
		sIn = sIn * nVox2D;
		memcpy(&imX16[sOut], &im16[sIn], nVox2D * sizeof(unsigned short)); // memcpy( dest, src, bytes)
	}
	char niiFilenameCrop[2048] = {""};
	strcat(niiFilenameCrop, niiFilename);
	strcat(niiFilenameCrop, "_Crop");
	const int returnCode = nii_saveNII3D(niiFilenameCrop, hdrX, imX, opts, d);
	free(imX);
	free(sliceSums);
	return returnCode;
} // nii_saveCrop()

double dicomTimeToSec(double dicomTime) {
	// convert HHMMSS to seconds, 135300.024 -> 135259.731 are 0.293 sec apart
	char acqTimeBuf[64];
	snprintf(acqTimeBuf, sizeof acqTimeBuf, "%+013.5f", (double)dicomTime);
	int ahour, amin;
	double asec;
	int count = 0;
	sscanf(acqTimeBuf, "%3d%2d%lf%n", &ahour, &amin, &asec, &count);
	if (!count)
		return -1;
	return (ahour * 3600) + (amin * 60) + asec;
}

double acquisitionTimeDifference(struct TDICOMdata *d1, struct TDICOMdata *d2) {
	if (d1->acquisitionDate != d2->acquisitionDate)
		return -1; // to do: scans running across midnight
	double sec1 = dicomTimeToSec(d1->acquisitionTime);
	double sec2 = dicomTimeToSec(d2->acquisitionTime);
	// printMessage("%g\n",d2->acquisitionTime);
	if ((sec1 < 0) || (sec2 < 0))
		return -1;
	return (sec2 - sec1);
}

void checkDateTimeOrder(struct TDICOMdata *d, struct TDICOMdata *d1) {
	if (d->acquisitionDate < d1->acquisitionDate)
		return; // d1 occurred on later date
	if (d->acquisitionTime <= d1->acquisitionTime)
		return; // d1 occurred on later (or same) time
	if (d->imageNum > d1->imageNum)
		printWarning("Images not sorted in ascending instance number (0020,0013)\n");
	else
		printWarning("Images sorted by instance number [0020,0013](%d..%d), but AcquisitionTime [0008,0032] suggests a different order (%g..%g) \n", d->imageNum, d1->imageNum, d->acquisitionTime, d1->acquisitionTime);
}

void checkSliceTiming(struct TDICOMdata *d, struct TDICOMdata *d1, int verbose, int isForceSliceTimeHHMMSS, struct nifti_1_header *hdr, int nConvert) {
	// detect images with slice timing errors. https://github.com/rordenlab/dcm2niix/issues/126
	// modified 20190704: this function now ensures all slice times are in msec
	if ((d->TR < 0.0) || (d->CSA.sliceTiming[0] < 0.0))
		return; // no slice timing
	if (d->manufacturer == kMANUFACTURER_PHILIPS)
		return; // Philips does not provide slice timing details in DICOM
	if (d->manufacturer == kMANUFACTURER_GE)
		return; // compute directly from Protocol Block
	if ((d->modality == kMODALITY_PT) || (d->modality == kMODALITY_US) || (d->modality == kMODALITY_CT) || (d->modality == kMODALITY_SEG))
		return; // issue407
	int nSlices = 0;
	while ((nSlices < kMaxEPI3D) && (d->CSA.sliceTiming[nSlices] >= 0.0))
		nSlices++;
	if (nSlices < 2)
		return;
	if (d->CSA.sliceTiming[kMaxEPI3D - 1] < -1.0) // the value -2.0 is used as a flag for negative MosaicRefAcqTimes in checkSliceTimes(), see issue 271
		printWarning("Adjusting for negative MosaicRefAcqTimes (issue 271).\n");
	bool isSliceTimeHHMMSS = (d->manufacturer == kMANUFACTURER_UIH);
	if (isForceSliceTimeHHMMSS)
		isSliceTimeHHMMSS = true;
	// if (d->isXA10A) isSliceTimeHHMMSS = true; //for XA10 use TimeAfterStart 0x0021,0x1104 -> Siemens de-identification can corrupt acquisition ties https://github.com/rordenlab/dcm2niix/issues/236
	if (isSliceTimeHHMMSS) { // handle midnight crossing
		for (int i = 0; i < nSlices; i++)
			d->CSA.sliceTiming[i] = dicomTimeToSec(d->CSA.sliceTiming[i]);
		float minT = d->CSA.sliceTiming[0];
		float maxT = minT;
		for (int i = 0; i < nSlices; i++) {
			if (d->CSA.sliceTiming[i] < minT)
				minT = d->CSA.sliceTiming[i];
			if (d->CSA.sliceTiming[i] > maxT) // audit 2026-06-06 M7: was < which kept maxT stuck at minT
				maxT = d->CSA.sliceTiming[i];
		}
		// printf("%d %g ---> %g..%g\n", nSlices, d->TR, minT, maxT);
		float kMidnightSec = 86400;
		float kNoonSec = 43200;
		if ((maxT - minT) > kNoonSec) { // volume started before midnight but ended next day!
			// identify and fix 'Cinderella error' where clock resets at midnight: untested
			printWarning("Acquisition crossed midnight: check slice timing\n");
			for (int i = 0; i < nSlices; i++)
				if (d->CSA.sliceTiming[i] > kNoonSec)
					d->CSA.sliceTiming[i] = d->CSA.sliceTiming[i] - kMidnightSec;
			minT = d->CSA.sliceTiming[0];
			for (int i = 0; i < nSlices; i++)
				if (d->CSA.sliceTiming[i] < minT)
					minT = d->CSA.sliceTiming[i];
		}
		for (int i = 0; i < nSlices; i++)
			d->CSA.sliceTiming[i] = d->CSA.sliceTiming[i] - minT;
	} // XA10/UIH: HHMMSS -> Sec
	float minT = d->CSA.sliceTiming[0];
	float maxT = minT;
	for (int i = 0; i < kMaxEPI3D; i++) {
		if (d->CSA.sliceTiming[i] < 0.0)
			break;
		if (d->CSA.sliceTiming[i] < minT)
			minT = d->CSA.sliceTiming[i];
		if (d->CSA.sliceTiming[i] > maxT)
			maxT = d->CSA.sliceTiming[i];
	}
	// check if 2nd image has valid slice timing
	float minT1 = d1->CSA.sliceTiming[0];
	float maxT1 = minT1;
	for (int i = 0; i < nSlices; i++) {
		// if (d1->CSA.sliceTiming[i] < 0.0) break;
		if (d1->CSA.sliceTiming[i] < minT1)
			minT1 = d1->CSA.sliceTiming[i];
		if (d1->CSA.sliceTiming[i] > maxT1)
			maxT1 = d1->CSA.sliceTiming[i];
	}
	int isIssue870 = !isSameFloatGE(maxT - minT, maxT1 - minT1);
	if ((maxT1 < 0.0) && (minT1 < 0.0)) {
		// issue 797 e.g. E11 2D slices where acquisition time used
		// in this case d1->csa is not populated
		if (((maxT - minT) > d->TR) && (!d->isLocalizer) && (!d->isDerived))
			printWarning("Issue797: Check slice timing range %g..%g, TA= %g, TR=%g ms)\n", minT, maxT, maxT - minT, d->TR);
		isIssue870 = 0;
	}
	if (isSliceTimeHHMMSS) // convert HHMMSS to msec
		for (int i = 0; i < kMaxEPI3D; i++)
			d->CSA.sliceTiming[i] = dicomTimeToSec(d->CSA.sliceTiming[i]) * 1000.0;
	float TRms = d->TR; // d->TR in msec!
	if ((minT != maxT) && (maxT <= TRms)) {
		if (verbose != 0)
			printMessage("Slice timing range appears reasonable (range %g..%g, TR=%g ms)\n", minT, maxT, TRms);
		if (!isIssue870)
			return; // looks fine
	}
	if ((minT == maxT) && (d->is3DAcq))
		return; // fine: 3D EPI
	if ((minT == maxT) && (d->CSA.multiBandFactor == d->CSA.mosaicSlices))
		return; // fine: all slices single excitation
	if ((strlen(d->seriesDescription) > 0) && (strstr(d->seriesDescription, "SBRef") != NULL))
		return; // fine: single-band calibration data, the slice timing WILL exceed the TR
	if ((nConvert == (hdr->dim[3] * hdr->dim[4])) && ((maxT - minT) <= TRms) && ((maxT - minT) > 0.0))
		return; // assume issue875
	// issue 1007: report all values in ms for consistency with TR.
	// minT/maxT are in sec for HHMMSS vendors (d converted at line 6828), ms otherwise.
	// minT1/maxT1 are raw HHMMSS for HHMMSS vendors, ms otherwise; within-minute diffs equal seconds.
	float minTms = minT, maxTms = maxT, minT1ms = minT1, maxT1ms = maxT1;
	if (isSliceTimeHHMMSS) {
		minTms = minT * 1000.0;
		maxTms = maxT * 1000.0;
		minT1ms = dicomTimeToSec(minT1) * 1000.0;
		maxT1ms = dicomTimeToSec(maxT1) * 1000.0;
	}
	if (isIssue870) {
		printWarning("Issue870: Slice timing range of first volume: range %g..%g ms, TA=%g ms, TR=%g ms\n", minTms, maxTms, maxTms - minTms, TRms);
		printWarning("Issue870: Slice timing range of 2nd volume: TA=%g ms, TR=%g ms\n", maxT1ms - minT1ms, TRms);
	} else if (verbose > 1) {
		printMessage("Slice timing range of first volume: range %g..%g ms, TR=%g ms\n", minTms, maxTms, TRms);
		printMessage("Slice timing range of 2nd volume: TA=%g ms, TR=%g ms\n", maxT1ms - minT1ms, TRms);
	}
	int mbFactor = 0;
	if ((minT1 < maxT1) && (minT1 > 0.0) && ((maxT1 - minT1) <= TRms)) { // issue 429: 2nd volume may not start from zero
		for (int i = 0; i < nSlices; i++) {
			d1->CSA.sliceTiming[i] -= minT1;
			if (isSameFloatGE(d1->CSA.sliceTiming[i], 0.0))
				mbFactor++;
		}
		maxT1 -= minT1;
		minT1 -= minT1;
	}
	if ((minT1 < 0.0) && (d->rtia_timerGE >= 0.0))
		return;				// use rtia timer
	if (minT1 < 0.0) {		// https://github.com/neurolabusc/MRIcroGL/issues/31
		if (d->isDerived) { // slice timing not relevant for derived data, values mangled with Siemens XA30
			d->CSA.sliceTiming[0] = -1.0;
			return;
		}
		if ((d->modality == kMODALITY_MR) && (!d->isLocalizer))
			printWarning("Siemens MoCo? Bogus slice timing (range %g..%g, TR=%g seconds)\n", minT1, maxT1, TRms);
		return;
	}
	if (((d->isLocalizer) || (d->isDerived)) && ((minT1 == maxT1) || (maxT1 >= TRms))) {
		// no need to store or report non-sensical slice times for derived or localizers
		d->CSA.sliceTiming[0] = -1.0;
		return;
	}
	if ((!d->isLocalizer) && ((minT1 == maxT1) || (maxT1 >= TRms))) { // both first and second image corrupted
		// Single-volume acquisitions (anatomical T1w/T2w/FLAIR/SPACE/MPRAGE)
		// have TR == per-slice repetition time, NOT volume time. Slice
		// acquisitionTimes legitimately span the whole scan duration (many
		// TRs in TSE) so `maxT1 >= TR` is the normal case there, not a
		// corruption. The slice timing also isn't meaningful for
		// non-time-series data downstream. Treat the same way the
		// localizer/derived branch above does: clear the array silently.
		// EPI sequences (BOLD/DWI) keep their slice times <= TR (one volume
		// per TR), so single-volume EPI never falls into this branch —
		// preserving the Issue870 multiband-factor detection path for
		// single-volume CMRR multiband scans.
		if (hdr->dim[4] < 2) {
			d->CSA.sliceTiming[0] = -1.0;
			return;
		}
		printWarning("Slice timing appears corrupted (range %g..%g, TR=%g ms)\n", minT1, maxT1, TRms);
		return;
	}
	// 1st image corrupted, but 2nd looks ok - substitute values from 2nd image
	// issue 1007: for HHMMSS manufacturers (e.g. UIH) d was converted to msec above
	// but d1 is still in sec (within-minute HHMMSS diffs), so scale before substitution
	float d1scale = isSliceTimeHHMMSS ? 1000.0 : 1.0;
	for (int i = 0; i < kMaxEPI3D; i++) {
		if (d1->CSA.sliceTiming[i] < 0.0) {
			d->CSA.sliceTiming[i] = d1->CSA.sliceTiming[i];
			break;
		}
		d->CSA.sliceTiming[i] = d1->CSA.sliceTiming[i] * d1scale;
	}
	if ((mbFactor > 1) && (mbFactor > d1->CSA.multiBandFactor)) {
		// Issue870: slice-timing analysis estimated a higher multiband
		// factor than the DICOM CSA reports. On Siemens scanners (esp.
		// XA-line running CMRR multiband sequences) the CSA tag is often
		// stale (reports 1 even when the sequence is MB4), so the estimate
		// is the truth. Override CSA but suppress the warning when we have
		// independent positive evidence the data IS multiband:
		//   1. d1->imageTypeText contains "_MB_" — the Siemens private
		//      per-frame ImageType marker (0021,1175 / 0021,1075 after
		//      private-creator remap; e.g. "ORIGINAL_PRIMARY_M_MB_DIS2D").
		//   2. d1->imageComments contains "Unaliased MB" — the CMRR text
		//      marker the sequence writes into (0020,4000) ImageComments
		//      (e.g. "Not for diagnostic use, Unaliased MB4/PE4/LB").
		// Either signal alone is a deliberate vendor declaration that the
		// acquisition is multiband; the CSA report of 1 is the false
		// alarm, not the estimate.
		bool hasMbEvidence =
			(strstr(d1->imageTypeText, "_MB_") != NULL) ||
			(strstr(d1->imageComments, "Unaliased MB") != NULL);
		if (!hasMbEvidence)
			printWarning("Issue870 ParallelReductionFactorOutOfPlane estimated as %d but DICOM reports %d\n", mbFactor, d1->CSA.multiBandFactor);
		d1->CSA.multiBandFactor = mbFactor;
	}
	d->CSA.multiBandFactor = d1->CSA.multiBandFactor;
} // checkSliceTiming()

void setMultiBandFactor(int dim3, uint64_t indx0, struct TDICOMdata *dcmList) {
	float mn = dcmList[indx0].CSA.sliceTiming[0];
	// first pass: find minimum
	for (int v = 0; v < dim3; v++)
		mn = fminf(dcmList[indx0].CSA.sliceTiming[v], mn);
	// second pass: all times relative to min (i.e. make min = 0)
	int mb = 0;
	for (int v = 0; v < dim3; v++) {
		dcmList[indx0].CSA.sliceTiming[v] -= mn;
		if (isSameFloatGE(dcmList[indx0].CSA.sliceTiming[v], 0.0))
			mb++;
	}
	if ((dcmList[indx0].CSA.multiBandFactor < 2) && (mb > 1) && (mb < dim3))
		dcmList[indx0].CSA.multiBandFactor = mb;
} // setMultiBandFactor()

void sliceTimingXA(struct TDCMsort *dcmSort, struct TDICOMdata *dcmList, struct nifti_1_header *hdr, int verbose, const char *filename, int nConvert) {
	// Siemens XA10 slice timing
	//  Ignore first volume: For an example of erroneous first volume timing, see series 10 (Functional_w_SMS=3) https://github.com/rordenlab/dcm2niix/issues/240
	//  an alternative would be to use 0018,9074 - this would need to be converted from DT to Secs, and is scrambled if de-identifies data see enhanced de-identified series 26 from issue 236
	uint64_t indx0 = dcmSort[0].indx; // first volume
	if ((!dcmList[indx0].isXA) || (hdr->dim[3] < 1) || (hdr->dim[4] < 2))
		return;
	if (hdr->dim[3] > kMaxEPI3D) {
		printWarning("Unable to set Siemens XA sliceTiming due to excessive slices per volume (%d).\n", hdr->dim[3]);
		return;
	} else if (nConvert > hdr->dim[4]) {
		// XA enhanced DICOM saves 1 file per 3D volume, classic DICOM saves multiple volumes
		printWarning("4D Siemens XA images should be exported as enhanced not classic DICOM. Slice times and other properties may be inaccurate.\n");
	}
	if ((nConvert == (hdr->dim[3] * hdr->dim[4])) && (hdr->dim[3] < (kMaxEPI3D - 1)) && (hdr->dim[3] > 1)) {
		// issue875 use 2nd volume
		int offset = 0;
		if (hdr->dim[4] > 1)
			offset = hdr->dim[3];
		// XA11 2D classic: nb XA30 in `MFSPLIT` will save each 3D volume from 4D timeseries as a unique series number!
		for (int v = 0; v < hdr->dim[3]; v++)
			dcmList[indx0].CSA.sliceTiming[v] = dcmList[dcmSort[v + offset].indx].CSA.sliceTiming[0];
		setMultiBandFactor(hdr->dim[3], indx0, dcmList);
	} else if ((nConvert == (hdr->dim[4])) && (hdr->dim[3] < (kMaxEPI3D - 1)) && (hdr->dim[3] > 1) && (hdr->dim[4] > 1)) {

		// XA10 mosaics - these are missing a lot of information
		// get slice timing from second volume
		for (int v = 0; v < hdr->dim[3]; v++)
			dcmList[indx0].CSA.sliceTiming[v] = dcmList[dcmSort[1].indx].CSA.sliceTiming[v];
		setMultiBandFactor(hdr->dim[3], indx0, dcmList);
		return; // we have subtracted min
	}
	// issue429: subtract min
	float mn = dcmList[indx0].CSA.sliceTiming[0];
	for (int v = 0; v < hdr->dim[3]; v++)
		mn = min(mn, dcmList[indx0].CSA.sliceTiming[v]);
	if (isSameFloatGE(mn, 0.0))
		return;
	for (int v = 0; v < hdr->dim[3]; v++)
		dcmList[indx0].CSA.sliceTiming[v] -= mn;
} // sliceTimingXA()

void sliceTimeGE(struct TDICOMdata *d, int mb, int dim3, float TR, bool isInterleaved, float geMajorVersion, bool is27r3, float groupDelaysec) {
	// mb : multiband factor
	// dim3 : number of slices in volume
	// TRsec : repetition time in seconds
	// isInterleaved : interleaved or sequential slice order
	// geMajorVersion: version, e.g. 29.0
	// is27r3 : software release 27.0 R03 or later
	if (dim3 > kMaxEPI3D)
		return; // local `sliceTiming` and d->CSA.sliceTiming are sized kMaxEPI3D
	float sliceTiming[kMaxEPI3D];
	// multiband can be fractional! 'extra' slices discarded
	int nExcitations = ceil(float(dim3) / float(mb));
	if ((mb > 1) && (geMajorVersion < 26.0)) {
		printWarning("Unable to determine slice times for early GE HyperBand.\n");
		d->CSA.sliceTiming[0] = -1;
		return;
	}
	if ((mb > 1) && (!is27r3) && ((nExcitations % 2) == 0)) { // number of slices divided by MB factor should is Even
		nExcitations++;										  // https://osf.io/q4d53/wiki/home/; Figure 3 of https://pubmed.ncbi.nlm.nih.gov/26308571/
	}
	// int nDiscardedSlices = (nExcitations * mb) - dim3;
	float secPerSlice = (TR - groupDelaysec) / (nExcitations);
	if (!isInterleaved) {
		for (int i = 0; i < nExcitations; i++)
			sliceTiming[i] = i * secPerSlice;
	} else {
		int nOdd = (nExcitations - 1) / 2;
		for (int i = 0; i < nExcitations; i++) {
			if (i % 2 == 0) // ODD slices since we index from 0!
				sliceTiming[i] = (i / 2) * secPerSlice;
			else
				sliceTiming[i] = (nOdd + ((i + 1) / 2)) * secPerSlice;
		} // for each slice
		if ((mb > 1) && (is27r3) && (isInterleaved) && (nExcitations > 2) && ((nExcitations % 2) == 0)) {
			float tmp = sliceTiming[nExcitations - 1];
			sliceTiming[nExcitations - 1] = sliceTiming[nExcitations - 3];
			sliceTiming[nExcitations - 3] = tmp;
			// printf("SWAP!\n");
		}
	} // if interleaved
	for (int i = 0; i < dim3; i++)
		sliceTiming[i] = sliceTiming[i % nExcitations];
// #define testSliceTimesGE //note that early GE HyperBand sequences reported single-band values in x0021x105E
#ifdef testSliceTimesGE
	float maxErr = 0.0;
	for (int i = 0; i < dim3; i++)
		maxErr = max(maxErr, fabs(sliceTiming[i] - d->CSA.sliceTiming[i]));
	if ((d->CSA.sliceTiming[0] >= 0.0) && (maxErr > 1.0)) { // allow a 1.0 msec tolerance for rounding
		printMessage("GE estimated slice times differ from reported (max error: %g)\n", maxErr);
		printMessage("Slice\tEstimated\tReported\n");
		for (int i = 0; i < dim3; i++) {
			printMessage("%d %g %g\n", i, sliceTiming[i], d->CSA.sliceTiming[i]);
			maxErr = max(maxErr, fabs(sliceTiming[i] - d->CSA.sliceTiming[i]));
		}
	}
#endif
	for (int i = 0; i < dim3; i++)
		d->CSA.sliceTiming[i] = sliceTiming[i];
} // sliceTimeGE()

void readSoftwareVersionsGE(char softwareVersionsGE[], int verbose, char geVersionPrefix[], float *geMajorVersion, int *geMajorVersionInt, int *geMinorVersionInt, int *geReleaseVersionInt, bool *is27r3) {
	// softwareVersionsGE
	//	"27\LX\MR Software release:RX27.0_R02_1831.a" -> 27
	//	"28\LX\MR29.1_EA_2039.g" -> 29
	//  "30\LX\SIGNA_LX1.MR30.0_R01_2236.d" -> 30; see issue 634
	// geVersionPrefix
	//	RX27.0_R02_1831.a -> RX
	//	MR29.1_EA_2039.g -> MR
	// geMajorVersion
	//	RX27.0_R02_1831.a -> 27.0
	//	MR29.1_EA_2039.g -> 29.1
	// geMajorVersionInt
	//	RX27.0_R02_1831.a -> 27
	//	MR29.1_EA_2039.g -> 29
	// geMinorVersionInt
	//	RX27.0_R02_1831.a -> 0
	//	MR29.1_EA_2039.g -> 1
	// geReleaseVersionInt
	//	EA->0, R01->1, R02->2, R03->4
	//	RX27.0_R02_1831.a -> 2
	//	MR29.1_EA_2039.g -> 0
	int len = 0;
	bool ismatched = false;
	int substrlen = 0;

	// If softwareVersionsGE is 30\LX\SIGNA_LX1.MR30.0_R01_2236.d; see issue 634
	char *sepStart = strstr(softwareVersionsGE, "SIGNA_LX1");
	if (ismatched == false) {
		if (sepStart != NULL) {
			ismatched = true;
			substrlen = strlen("SIGNA_LX1");
			sepStart += substrlen + 1;
		}
	}
	// If softwareVersionsGE is 27\LX\MR Software release:RX27.0_R02_1831.a
	if (ismatched == false) {
		sepStart = strstr(softwareVersionsGE, "MR Software release");
		if (sepStart != NULL) {
			ismatched = true;
			substrlen = strlen("MR Software release");
			sepStart += substrlen + 1;
		}
	}
	// If softwareVersionsGE is 28\LX\MR29.1_EA_2039.g
	if (ismatched == false) {
		sepStart = strrchr(softwareVersionsGE, '\\');
		if (sepStart != NULL) {
			ismatched = true;
			sepStart += 1;
		}
	}
	// Default: start from the beginning
	if (ismatched == false) {
		sepStart = softwareVersionsGE;
	}
	len = 12; // RX27.0_R02_, plus nul terminator
	char *versionString = (char *)malloc(sizeof(char) * len);
	versionString[len - 1] = 0;
	memcpy(versionString, sepStart, len - 1);
	char c1, c2, c3, c4;
	// RX27.0_R02_ or MR29.1_EA_2
	int fields = sscanf(versionString, "%c%c%d.%d_%c%c%d", &c1, &c2, geMajorVersionInt, geMinorVersionInt, &c3, &c4, geReleaseVersionInt);
	memcpy(geVersionPrefix, &c1, 1);
	memcpy(geVersionPrefix + 1, &c2, 1);
	if ((fields >= 6) && (c3 == 'E') && (c4 == 'A')) {
		*geReleaseVersionInt = 0;
	}
	free(versionString);
	*geMajorVersion = (float)*geMajorVersionInt + (float)0.1 * (float)*geMinorVersionInt;
	*is27r3 = ((*geMajorVersion >= 27.1) || ((*geMajorVersionInt == 27) && (*geReleaseVersionInt >= 3)));
	if (verbose > 1) {
		printMessage("GE Software VersionSting: %s\n", softwareVersionsGE);
		printMessage("GE Software VersionPrefix: %s\n", geVersionPrefix);
		printMessage("GE Software MajorVersion: %d\n", *geMajorVersionInt);
		printMessage("GE Software MinorVersion: %d\n", *geMinorVersionInt);
		printMessage("GE Software ReleaseVersion: %d\n", *geReleaseVersionInt);
		printMessage("GE Software is27r3: %d\n", *is27r3);
	}
} // readSoftwareVersionsGE()

void sliceTimingGE_Testx0021x105E(struct TDICOMdata *d, struct TDCMopts opts, struct nifti_1_header *hdr, struct TDCMsort *dcmSort, struct TDICOMdata *dcmList) {
	if ((!opts.isTestx0021x105E) || (hdr->dim[3] < 2) || (hdr->dim[4] < 1))
		return;
	if (d->rtia_timerGE <= 0.0) {
		printMessage("DICOM images do not report RTIA timer(0021,105E)\n");
		return;
	}
	int j = hdr->dim[3];
	float sliceTiming[kMaxEPI3D];
	float mn = INFINITY;
	for (int v = 0; v < hdr->dim[3]; v++) {
		sliceTiming[v] = dcmList[dcmSort[v + j].indx].rtia_timerGE;
		mn = min(mn, sliceTiming[v]);
	}
	if (mn < 0.0)
		return;
	float mxErr = 0.0;
	for (int v = 0; v < hdr->dim[3]; v++) {
		sliceTiming[v] = (sliceTiming[v] - mn) * 1000.0; // subtract offset, convert sec -> ms
		mxErr = max(mxErr, float(fabs(sliceTiming[v] - d->CSA.sliceTiming[v])));
	}
	printMessage("Slice Timing Error between calculated and RTIA timer(0021,105E): %gms\n", mxErr);
	if ((mxErr < 1.0) && (opts.isVerbose < 1))
		return;
	for (int v = 0; v < hdr->dim[3]; v++)
		printMessage("\t%g\t%g\n", d->CSA.sliceTiming[v], sliceTiming[v]);
}

void reportProtocolBlockGE(struct TDICOMdata *d, const char *filename, int isVerbose) {
#ifdef myReadGeProtocolBlock
	if ((d->manufacturer != kMANUFACTURER_GE) || (d->modality != kMODALITY_MR))
		return;
	if ((d->protocolBlockStartGE < 1) || (d->protocolBlockLengthGE < 19)) {
		// if (isVerbose)
		printWarning("Missing GE protocol data block (0025,101B)\n");
		return;
	}
	int viewOrderGE = -1;
	int sliceOrderGE = -1;
	int mbAccel = -1;
	int nSlices = -1;
	float groupDelay = 0.0;
	char ioptGE[3000] = "";
	char seqName[kDICOMStrLarge] = "";
	geProtocolBlock(filename, d->protocolBlockStartGE, d->protocolBlockLengthGE, isVerbose, &sliceOrderGE, &viewOrderGE, &mbAccel, &nSlices, &groupDelay, ioptGE, seqName);
	size_t remaining_space = kDICOMStr - strlen(d->procedureStepDescription) - 1; // issue883
	strncat(d->procedureStepDescription, seqName, remaining_space);				  // issue790
#endif
} // bidsGE

void setBidsSiemens(struct TDICOMdata *d, int nConvert, int isVerbose, const char *filename) {
	char seqDetails[kDICOMStrLarge] = "";
	char acqStr[kDICOMStrLarge] = "";
	char preAcqStr[kDICOMStrLarge] = "";
	float inv1 = NAN;
	float inv2 = NAN;
	bool isDualTI = false;
	int lContrasts = 0; // detect me-mprage
#ifdef myReadAsciiCsa
	if ((d->CSA.SeriesHeader_offset > 0) && (d->CSA.SeriesHeader_length > 0)) {
		float shimSetting[8];
		char protocolName[kDICOMStrLarge], fmriExternalInfo[kDICOMStrLarge], coilID[kDICOMStrLarge], consistencyInfo[kDICOMStrLarge], coilElements[kDICOMStrLarge], wipMemBlock[kDICOMStrExtraLarge];
		TCsaAscii csaAscii;
		siemensCsaAscii(filename, &csaAscii, d->CSA.SeriesHeader_offset, d->CSA.SeriesHeader_length, shimSetting, coilID, consistencyInfo, coilElements, seqDetails, fmriExternalInfo, protocolName, wipMemBlock);
		inv1 = csaAscii.alTI[0] / 1000.0;
		inv2 = csaAscii.alTI[1] / 1000.0;
		lContrasts = csaAscii.lContrasts;
		if (csaAscii.lConc > 1) // issue 1024: concatenations = 3D-EPI "multi-echo shots"; used by the volume-TR formula fallback
			d->numberOfConcatenations = csaAscii.lConc;
		if ((d->accelFactOOP < 1.0) && (csaAscii.accelFact3D > 0)) // issue 1024: some XA 3D-EPI omit (0018,9155); fill-if-missing (DICOM tag wins) so the volume-TR fallback, which runs before nii_SaveBIDSX, can divide by it. Distinct from nii_SaveBIDSX:3033, which applies unconditional CSA precedence (issue672) to its by-value sidecar copy only — do not "unify" these.
			d->accelFactOOP = csaAscii.accelFact3D;
		// If parameter lInvContrasts exists in the protocol, a value of 1 indicates MPRAGE and a value of 2 MP2RAGE. Note that lInvContrasts is different from lContrasts and that only lInvContrasts must be considered.
		// If parameter lInvContrasts does not exist, then the presence of alTI[1] indicates that this is an MP2RAGE protocol. An MPRAGE protocol will only contain alTI[0].
		if (csaAscii.lInvContrasts == 1) // explicitly reports one TI
			inv2 = NAN;
		if ((!isnan(inv1)) && (!isnan(inv2)) && (inv1 > 0.0) && (inv2 > 0.0))
			isDualTI = true;
	}
#endif // myReadAsciiCsa
	char *dataTypeBIDS = d->CSA.bidsDataType;
	strcpy(dataTypeBIDS, "");
	char *suffixBIDS = d->CSA.bidsEntitySuffix;
	strcpy(suffixBIDS, "");
	char modalityBIDS[kDICOMStrLarge] = ""; // T1w, bold, dwi
	char recBIDS[kDICOMStrLarge] = "";		//_desc-preproc
	if (d->manufacturer != kMANUFACTURER_SIEMENS)
		return;
	bool isReportEcho = true; // do not report _echo for PD/T2 pair or fieldmap
	bool isMultiEcho = false;
	bool isDerived = d->isDerived; // report phase encoding direction
	bool isDirLabel = false;
	bool isPart = false;
	if (d->isHasPhase)
		isPart = true;
	bool isAddSeriesToRun = true; // except phasemap, where phasediff and magnitude have different series numbers but must share acq
	char seqName[kDICOMStrLarge];
	strcpy(seqName, d->sequenceName);
	if (strlen(d->sequenceName) < 2) // e.g. XA uses 0018,9005 while VE uses 0018,0024
		strcpy(seqName, d->pulseSequenceName);
	if (strlen(seqDetails) < 2)
		strcpy(seqDetails, seqName);
	if (strstr(d->imageType, "DERIVED")) {
		isDerived = true; // to do: respond to derived images
	}
	if (d->modality != kMODALITY_MR)
		return;
	// Non-spatial: ImageOrientationPatient (0020,0037) absent -> orient[] all
	// zero (e.g. Siemens derived color-FA, which drops spatial attributes). Such
	// an image cannot be placed in BIDS space, so discard it as "nonspatial"
	// (routes to derivatives/scanner) rather than mislabelling it Unknown.
	bool isNonSpatial = true;
	for (int i = 1; i <= 6; i++)
		if (d->orient[i] != 0.0)
			isNonSpatial = false;
	if (((d->xyzDim[3] < 2) && (nConvert < 1)) || (d->isLocalizer)) { // need nConvert or nifti header
		strcpy(dataTypeBIDS, "discard");
		strcpy(modalityBIDS, "localizer");
	} else if (isDerived && (strstr(d->imageType, "DIFFUSION") != NULL)) {
		// Scanner-derived diffusion maps (FA / colFA / trace / TENSOR / ADC):
		// computed on the console, not raw acquisitions, and BIDS has no raw
		// suffix for them. Discard — reproinx routes a "discard" BidsGuess to
		// derivatives/scanner/ (dropped by default, kept with --keep-derivatives)
		// rather than the raw tree. Raw DWI is ImageType ORIGINAL (not DERIVED).
		strcpy(dataTypeBIDS, "discard");
		strcpy(modalityBIDS, "derivedDWI");
	} else if (isNonSpatial) {
		strcpy(dataTypeBIDS, "discard");
		strcpy(modalityBIDS, "nonspatial");
	} else if (strstr(seqDetails, "b1map")) {
		// issue 751 nb both T1 and b1map can use tfl base
		// https://bids-specification.readthedocs.io/en/stable/appendices/qmri.html#tb1tfl-and-tb1rfm-specific-notes
		strcpy(dataTypeBIDS, "fmap");
		strcpy(modalityBIDS, "TB1TFL");
		if ((strstr(d->imageType, "FLIP ANGLE MAP")) || (strstr(d->imageType, "FLIP ANGLE MAP")))
			strcpy(preAcqStr, "famp");
		else
			strcpy(preAcqStr, "anat");
	} else if ((strstr(seqDetails, "ep3d") != NULL) && (d->is3DAcq) && (d->CSA.numDti == 0) && (strstr(seqDetails, "asl") == NULL)) { // 3D-EPI DWI/ASL fall through to their branches
		// 3D EPI research sequences (dzne_ep3d, vx_ep3d) report ScanningSequence "RM",
		// so the GR/EP tests below miss them. d->TR is still the per-shot TR here, but
		// AcquisitionDuration (s) separates fMRI volumes (seconds) from a
		// high-resolution T2*-weighted volume for SWI/QSM (minutes). A missing
		// AcquisitionDuration (0) falls back to func: only a BidsGuess.
		if (d->acquisitionDuration > 10.0) {
			strcpy(dataTypeBIDS, "anat");
			strcpy(modalityBIDS, "T2starw");
			isPart = true;
		} else {
			strcpy(dataTypeBIDS, "func");
			strcpy(modalityBIDS, "bold");
			isDirLabel = true;
		}
	} else if ((strstr(seqDetails, "tfl") != NULL) || (strstr(seqDetails, "mp2rage") != NULL) || (strstr(seqDetails, "wip925") != NULL)) { // prog_mprage
		strcpy(dataTypeBIDS, "anat");
		if (isDualTI)
			strcpy(modalityBIDS, "MP2RAGE");
		else { // bizarrely mprage can populate both alTI[0] alTI[1] see dcm_qa_xa30
			strcpy(modalityBIDS, "T1w");
			// bork inv2 = NAN;
		}
		if (strstr(d->imageType, "T1 MAP") != NULL) {
			strcpy(modalityBIDS, "T1map");
			isDualTI = false; // issue 750 derived from two images
		}
		if (strstr(d->imageType, "_UNI") != NULL) {
			isDualTI = false; // issue 750 derived from two images
			strcpy(modalityBIDS, "UNIT1");
			if (strstr(d->imageComments, "DENOISED IMAGE") != NULL)
				strcat(recBIDS, "denoise");
		}
		isDerived = false;																																																					   // issue750 Siemens E11 considers UNIT1 derived, but BIDS does not
	} else if ((d->CSA.numDti > 0) || (strstr(seqDetails, "_diff") != NULL) || (strstr(seqDetails, "resolve") != NULL) || (strstr(seqDetails, "PtkSmsVB13ADwDualSpinEchoEpi") != NULL) || (strstr(seqDetails, "ep2d_stejskal_386") != NULL)) { // prog_diff
		strcpy(dataTypeBIDS, "dwi");
		strcpy(modalityBIDS, "dwi");
		if (strstr(d->seriesDescription, "_SBRef") != NULL)
			strcpy(modalityBIDS, "sbref");
		// if seriesDesc trace", "fa", "adc"  isDerived = true;
		isDirLabel = true;
	} else if ((strstr(seqDetails, "fairest")) || (strstr(seqDetails, "_asl") != NULL) || (strstr(seqDetails, "_pasl") != NULL) || (strstr(seqDetails, "pcasl") != NULL) || (strstr(seqDetails, "PCASL") != NULL)) { // prog_asl: audit 2026-06-07 — AC=PERFUSION standalone term dropped; the fallback at setBidsFromAcquisitionContrast routes bare AC=PERFUSION to Unknown so DSC/DCE doesn't get misclassified as ASL (the vendor-positive Siemens ASL signals are the asl/pasl/pcasl sequence-name tokens above)
		// AC=PERFUSION standalone term used to also gate this branch; dropped
		// 2026-06-07 because PERFUSION also covers DSC/DCE and was misrouting
		// non-ASL contrast series to perf/asl. Bare AC=PERFUSION now falls
		// through to setBidsFromAcquisitionContrast, which returns early on
		// PERFUSION and lands the file in Unknown/.
		strcpy(dataTypeBIDS, "perf");
		strcpy(modalityBIDS, "asl");
		if (strstr(d->seriesDescription, "_m0") != NULL)
			strcpy(modalityBIDS, "m0scan");
	} else if (strstr(d->pulseSequenceName, "spcR") != NULL) {
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, (MRWeightingGuess(d, true, false) == kMRWeightingT1) ? "T1w" : "T2w"); // T1 SPACE, as in the \space branch
	} else if ((strstr(seqDetails, "tse_vfl") != NULL) || (strstr(seqDetails, "\\space") != NULL)) { // prog_tse_vfl / Siemens SPACE
		// SPACE = Sampling Perfection with Application-optimized Contrasts —
		// same variable-flip-angle TSE family as tse_vfl, marketing name on
		// XA-line scanners. Match `\space` (backslash-prefixed) to avoid
		// false-positives on substrings like "spaceship".
		strcpy(dataTypeBIDS, "anat");
		// pulseSequenceName must be in the FLAIR check too: on XA-line Siemens,
		// d->sequenceName can be empty while d->pulseSequenceName carries
		// "*spcir_220ns" (the inversion-recovery variant signal).
		if ((strstr(seqDetails, "spcir") != NULL) ||
			(strstr(d->sequenceName, "spcir") != NULL) ||
			(strstr(d->pulseSequenceName, "spcir") != NULL))
			strcpy(modalityBIDS, "FLAIR");
		else if (MRWeightingGuess(d, true, false) == kMRWeightingT1) // T1 SPACE: short TE + short TR (e.g. TR 700, TE 11 ms); PD stays T2w as before
			strcpy(modalityBIDS, "T1w");
		else
			strcpy(modalityBIDS, "T2w");
	} else if (strstr(seqDetails, "tse") != NULL) { // prog_tse
		isReportEcho = false;						// do not report _echo for T2/PDw pair
		strcpy(dataTypeBIDS, "anat");
		if (strstr(d->sequenceName, "tir") != NULL)
			strcpy(modalityBIDS, "FLAIR");
		if ((strstr(d->sequenceName, "tse2d") != NULL) || (strstr(d->pulseSequenceName, "tse2d") != NULL)) {
			// Siemens tse2d is regular spin echo, not VFL (tse_vfl branch above
			// handles SPACE). Threshold moves 50ms -> 45ms with the unified helper.
			int w = MRWeightingGuess(d, true, false);
			if (w == kMRWeightingT2)
				strcpy(modalityBIDS, "T2w");
			else
				strcpy(modalityBIDS, "PDw"); // PD or Unknown — preserves legacy TE=0 -> PDw default
		}
	} else if ((strstr(seqDetails, "\\se") != NULL) || (strstr(d->pulseSequenceName, "*se2d") != NULL)) { // conventional spin echo (not tse/epse/ep2d_se): T1w/T2w/PDw by physics
		isReportEcho = false; // suppress _echo for PD/T2 pair
		int w = MRWeightingGuess(d, true, false);
		if (w != kMRWeightingUnknown) {
			strcpy(dataTypeBIDS, "anat");
			if (w == kMRWeightingT1)
				strcpy(modalityBIDS, "T1w");
			else if (w == kMRWeightingT2)
				strcpy(modalityBIDS, "T2w");
			else
				strcpy(modalityBIDS, "PDw");
		}
	} else if ((strstr(seqDetails, "ep2d_ase") != NULL)) { // prog_ep2d_se
		// oxygen extraction fraction(OEF) Asymmetric Spin Echo (ASE)
		// printWarning("BIDS does not yet specify `ase` data\n");
		// n.b. we do not specify dataTypeBIDS as not yet defined
		strcpy(modalityBIDS, "oef_ase");
	} else if ((strstr(seqDetails, "ep2d_se") != NULL)) { // prog_ep2d_se
		strcpy(dataTypeBIDS, "fmap");
		strcpy(modalityBIDS, "epi");
		isDirLabel = true;
	} else if ((strstr(seqDetails, "gre_field_mapping") != NULL)) { // prog_fmap
		isReportEcho = false;										// echo encoded in "_magnitude"
		isAddSeriesToRun = false;
		isPart = false;
		strcpy(dataTypeBIDS, "fmap");
		if (d->isHasPhase)
			strcpy(modalityBIDS, "phasediff");
		if (d->isHasMagnitude)
			snprintf(modalityBIDS, kDICOMStrLarge - strlen(modalityBIDS), "magnitude%d", d->echoNum);
		// printf("magnitude%d\n", d->echoNum);
		//} else if (( seqName,"_tfl2d1") == 0) || (strcmp(dcmList[indx].sequenceName, "_fl3d1_ns") == 0) || (strcmp(dcmList[indx].sequenceName, "_fl2d1"
	} else if ((strstr(seqDetails, "\\trufi") != NULL) || (strstr(seqName, "fl3d1_ns") != NULL) || (strstr(seqName, "fl2d1") != NULL) || (strstr(seqName, "tfl2d1") != NULL)) { // localizers
		strcpy(dataTypeBIDS, "discard");
		strcpy(modalityBIDS, "localizer");
	} else if ((strstr(seqName, "fl3d1r") != NULL) || (strstr(seqName, "fl2d1") != NULL) || (strstr(seqName, "tfl2d1") != NULL)) { // localizers
		// nb ToF fl3d1r_ts fl3d1r_t70 fl3d1r7t but check for fl3d1r SWI
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "angio");
	} else if (strstr(seqDetails, "fl3d_vibe") != NULL) {
		// Siemens VIBE (Volumetric Interpolated Breath-hold) — fl3d_vibe
		// can be tuned as T1w (high FA), PDw (low FA), or T2*-weighted
		// (long TE). Classify by Ernst-angle physics so the BIDS suffix
		// reflects the actual contrast rather than the marketing label
		// (which is always "vibe"). MRWeightingGuess returns Unknown when
		// any input is missing — cascade then falls through to the trailing
		// "derived" clobber. fl3d_vibe is GRE, not VFL.
		int w = MRWeightingGuess(d, false, false);
		if (w != kMRWeightingUnknown) {
			strcpy(dataTypeBIDS, "anat");
			if (w == kMRWeightingT2starw)
				strcpy(modalityBIDS, "T2starw");
			else if (w == kMRWeightingT1)
				strcpy(modalityBIDS, "T1w");
			else
				strcpy(modalityBIDS, "PDw"); // PD or mixed structural default
			isPart = true;
		}
	} else if (strstr(seqDetails, "ep_seg_fid") != NULL) {
		// n.b. large echoTrainLength even for single echo acquisition
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "T2starw");
		isPart = true;
		if (strstr(d->seriesDescription, "mIP") != NULL) { // derived minimum intensity
			strcpy(dataTypeBIDS, "discard");
			strcpy(modalityBIDS, "mIP");
		}
		if (strstr(d->seriesDescription, "SWI_Images") != NULL) { // derived SWI
			strcpy(dataTypeBIDS, "discard");
			strcpy(modalityBIDS, "SWI_Images");
		}
	} else if (strstr(seqDetails, "gre") != NULL) { // prog_gre
		// printf("GRE T2starw or if MEGRE\n");
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "T2starw");
		if ((d->echoNum > 1) || (lContrasts > 1)) {
			strcpy(modalityBIDS, "MEGRE");
			isMultiEcho = true;
		}
		isPart = true;
	} else if ((strstr(seqDetails, "AALScout") != NULL) || (strstr(seqDetails, "haste") != NULL)) { // localizer: unused
		strcpy(dataTypeBIDS, "discard");
		strcpy(modalityBIDS, "localizer");
	} else if ((strstr(seqDetails, "_bold")) || (strstr(seqDetails, "_pace")) || (strstr(d->imageType, "FMRI")) || (strstr(seqDetails, "ep2d_fid"))) { // prog_bold
		// Anchor "pace" on "_pace" so "Space" / "_space" no longer match —
		// Siemens PACE (Prospective Acquisition Correction) sequences are
		// always written as e.g. ep2d_bold_PACE / ep2d_pace, never bare
		// "pace". The pre-fix substring match was the bug behind the FLAIR
		// (`*spcir_220ns` over `\space`) being misclassified as func/bold.
		strcpy(dataTypeBIDS, "func");
		strcpy(modalityBIDS, "bold");
		isDirLabel = true;
		// _SBRef in SeriesDescription is the single-pass clue that a BOLD-EPI
		// series is actually the Single-Band Reference (SBRef) volume that
		// pairs with the main multiband acquisition. The previous gate
		// required d->protocolName to start with "func_" (old Siemens
		// convention) which silently skipped ReproIn-style "func-..." names
		// (and any other modern protocol naming). Match the unconditional
		// DWI-branch pattern at line 8308: SeriesDescription contains "_SBRef"
		// → sbref, regardless of protocol prefix.
		if (strstr(d->seriesDescription, "_SBRef") != NULL)
			strcpy(modalityBIDS, "sbref");
		if (d->isNoRF) // RF-off volumes are noise, not BOLD/SBRef
			strcpy(modalityBIDS, "noRF");
		// todo issue753: infer task from d->protocolName here (was the original
		// purpose of the gate; leave the TODO so the inference work is tracked).
	} else if (strstr(d->sequenceName, "*epse2d") != NULL) {
		// pepolar?
		strcpy(dataTypeBIDS, "fmap");
		strcpy(modalityBIDS, "epi");
		isDirLabel = true;
	}
	// SWI override: any image whose ImageType array contains the token
	// "SWI" is T2*-weighted gradient-echo data per BIDS (T2starw). Fires
	// regardless of which sequence-name branch above matched (or whether
	// the trailing `if (isDerived)` would otherwise clobber to "derived").
	// Covers EPI-based SWI (e.g. *swi3d_epr on XA80) that does not match
	// any of the fl3d/gre/ep_seg_fid patterns, plus MINIMUM and SWI_Images
	// derived projections that the user wants surfaced as anat rather than
	// routed to derivatives/scanner/. ImageType is underscore-joined so
	// `_SWI` is a substring match; no `_SWIRL`-type ImageType token occurs in practice.
	if (strstr(d->imageType, "_SWI") != NULL) {
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "T2starw");
		isPart = true;
		isDerived = false;
	}
	strcpy(acqStr, "_acq-");
	strcat(acqStr, preAcqStr);
	int len = strlen(seqName);
	if (len > 0) {
		for (int i = 0; i < len; i++) {
			char ch = seqName[i];
			if (ch == '*')
				continue;
			if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))
				strncat(acqStr, &ch, 1);
			if (isdigit(ch))
				break;
		}
	} // len > 0
	if (d->accelFactPE > 1)
		snprintf(acqStr + strlen(acqStr), kDICOMStrLarge - strlen(acqStr), "p%d", (int)round(d->accelFactPE));
	if (d->CSA.multiBandFactor > 1)
		snprintf(acqStr + strlen(acqStr), kDICOMStrLarge - strlen(acqStr), "m%d", (int)round(d->CSA.multiBandFactor));
	strcat(suffixBIDS, acqStr);
	// add _rec
	//  https://bids-specification.readthedocs.io/en/stable/05-derivatives/02-common-data-types.html#common-file-level-metadata-fields
	if (strlen(recBIDS) > 0) {
		strcat(suffixBIDS, "_rec-");
		strcat(suffixBIDS, recBIDS);
	}
	// add dir
	// nb for func dir comes before echo
	int phPos = d->CSA.phaseEncodingDirectionPositive;
	if (isDirLabel) {
		char dirLabel[kDICOMStrLarge] = "_dir-";
		if (d->phaseEncodingRC == 'C') {
			if (phPos)
				strcat(dirLabel, "AP");
			else
				strcat(dirLabel, "PA");
		} else {
			if (phPos)
				strcat(dirLabel, "RL");
			else
				strcat(dirLabel, "LR");
		}
		strcat(suffixBIDS, dirLabel);
	}
	// add run
	if (isAddSeriesToRun)
		snprintf(suffixBIDS + strlen(suffixBIDS), kDICOMStrLarge - strlen(suffixBIDS), "_run-%ld", d->seriesNum);
	// add echo
	if (isReportEcho)
		if ((d->echoNum > 1) || (isMultiEcho) || ((d->isMultiEcho) && (d->echoNum > 0)))
			snprintf(suffixBIDS + strlen(suffixBIDS), kDICOMStrLarge - strlen(suffixBIDS), "_echo-%d", d->echoNum);
	// add inv
	//  https://bids-specification.readthedocs.io/en/stable/appendices/entities.html#inv
	if (isDualTI) {
		// n.b. Siemens uses alTI[0]/alTI[1] for inversion times: alTI[2] used by ASL
		int invIdx = 1;
		if (isSameFloatGE(d->TI, inv2))
			invIdx = 2;
		snprintf(suffixBIDS + strlen(suffixBIDS), kDICOMStrLarge - strlen(suffixBIDS), "_inv-%d", invIdx);
	}
	// add part
	if (isPart) {
		if (d->isHasPhase)
			strcat(suffixBIDS, "_part-phase");
		if (d->isHasMagnitude)
			strcat(suffixBIDS, "_part-mag");
	}
	if (strlen(modalityBIDS) > 0) {
		strcat(suffixBIDS, "_");
		strcat(suffixBIDS, modalityBIDS);
	}
	if ((isVerbose > 0) || (strlen(dataTypeBIDS) < 1))
		printMessage("::autoBids:Siemens CSAseqFname:'%s' pulseSeq:'%s' seqName:'%s'\n",
					 seqDetails, d->pulseSequenceName, d->sequenceName);
	if (isDerived && (strstr(dataTypeBIDS, "discard") == NULL))
		strcpy(dataTypeBIDS, "derived"); // do not clobber an explicit discard
	// (e.g. nonspatial color-FA, classified discard/nonspatial above)
	// bork - ARC data follows
	/*
	if (strstr(dataTypeBIDS, "dwi")) {
		if (strstr(d->protocolName, "12 dirs"))
			strcpy(dataTypeBIDS, "discard");
	}
	if (strstr(dataTypeBIDS, "fmap"))
		strcpy(dataTypeBIDS, "discard");
	if (strstr(dataTypeBIDS, "perf"))
		strcpy(dataTypeBIDS, "discard");
	if (strstr(dataTypeBIDS, "func")) {
		if (d->TR > 9999) {
			if (nConvert < 60)
				strcpy(dataTypeBIDS, "discard");
			strcpy(d->CSA.bidsTask, "naming40");
		} else {
			if (!strcasestr(d->protocolName, "REST"))
				strcpy(dataTypeBIDS, "discard");
		}
		if (nConvert < 10)
			strcpy(dataTypeBIDS, "discard");
	}*/
} // setBidsSiemens()

void setBidsPhilips(struct TDICOMdata *d, int nConvert, int isVerbose) {
	if (d->manufacturer != kMANUFACTURER_PHILIPS)
		return;
	char *dataTypeBIDS = d->CSA.bidsDataType;
	strcpy(dataTypeBIDS, "");
	char *suffixBIDS = d->CSA.bidsEntitySuffix;
	strcpy(suffixBIDS, "");
	if (d->modality != kMODALITY_MR)
		return;
	char seqName[kDICOMStr] = "";
	strcpy(seqName, d->sequenceVariant);
	char modalityBIDS[kDICOMStrLarge] = ""; //_acq-FL3p2m2
	bool isReportEcho = true;
	bool isDerived = d->isDerived; // report phase encoding direction
	bool isAddSeriesToRun = true;
	bool isPart = false;
	// d->pulseSequenceName, d->scanningSequence, d->sequenceVariant)
	if (((d->xyzDim[3] < 4) && (nConvert < 4)) || (d->isLocalizer)) {
		strcpy(dataTypeBIDS, "discard");
		strcpy(modalityBIDS, "localizer");
	} else if (strstr(seqName, "MP") != NULL) {
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "T1w");
	} else if ((d->isDiffusion) && (strstr(seqName, "SK") != NULL) && (strstr(d->scanningSequence, "SE") != NULL)) {
		strcpy(dataTypeBIDS, "dwi");
		strcpy(modalityBIDS, "dwi");
	} else if ((strstr(d->imageType, "PERFUSION") != NULL) || (d->aslFlags != kASL_FLAG_NONE)) {
		// Two orthogonal Philips ASL signals:
		//   ImageType "PERFUSION" — top-level CS marker.
		//   aslFlags (Philips private (2005,1429) MRImageLabelType) — set when
		//     the per-frame value starts with 'L' (LABEL) or 'C' (CONTROL); the
		//     "SOURCE -" raw label/control series strip "PERFUSION" from the
		//     per-frame ImageType ("M\\SE\\M\\SE" / "M\\FFE\\M\\FFE") so the
		//     top-level check alone misses them.
		// Audit 2026-06-07: the third historical term `acquisitionContrast ==
		// kMRWeightingPerfusion` was dropped — DICOM (0008,9209) PERFUSION is
		// also the modality marker for DSC/DCE (the gad-bolus families), so
		// using it as a standalone ASL signal mis-classified DSC/DCE series
		// as ASL. Bare AC=PERFUSION without one of the two Philips signals
		// now falls through to setBidsFromAcquisitionContrast which routes
		// PERFUSION to Unknown — safer for non-ASL perfusion variants.
		strcpy(dataTypeBIDS, "perf");
		strcpy(modalityBIDS, "asl");
	} else if ((strstr(d->pulseSequenceName, "SEEPI") != NULL) && (!d->isDiffusion) && (strstr(seqName, "SK") != NULL) && (strstr(d->scanningSequence, "SE") != NULL)) {
		// pepolar? d->pulseSequenceName
		isAddSeriesToRun = false;
		strcpy(dataTypeBIDS, "fmap");
		strcpy(modalityBIDS, "epi");
		printWarning("Unable to estimate BIDS `_dir` for fmap epi as Philips DICOMs do not report phase encoding polarity\n");
	} else if ((!d->isDiffusion) && (strstr(seqName, "SK") != NULL) && (strstr(d->scanningSequence, "SE") != NULL)) {
		strcpy(dataTypeBIDS, "anat");
		if (false) //((strstr(d->scanningSequence, "IR") != NULL))
			strcpy(modalityBIDS, "FLAIR");
		else {
			// Philips SK+SE PD/T2 split. Threshold moves 40ms -> 45ms with the unified helper.
			int w = MRWeightingGuess(d, true, false);
			if (w == kMRWeightingT2)
				strcpy(modalityBIDS, "T2w");
			else
				strcpy(modalityBIDS, "PDw"); // PD or Unknown — preserves legacy TE=0 -> PDw default
		}
	} else if ((strstr(seqName, "SK") != NULL) && (strstr(d->scanningSequence, "IR") != NULL)) {
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "FLAIR");
	} else if ((strstr(d->imageType, "PERFUSION") != NULL) && (strstr(d->pulseSequenceName, "FEEPI") != NULL) && (strstr(seqName, "SK") != NULL) && (strstr(d->scanningSequence, "GR") != NULL)) {
		strcpy(dataTypeBIDS, "perf");
		strcpy(modalityBIDS, "asl");
	} else if (((d->rawDataRunNumber >= 1) || (strstr(d->pulseSequenceName, "FEEPI") != NULL)) && (strstr(seqName, "SK") != NULL) && (strstr(d->scanningSequence, "GR") != NULL)) {
		// nb older Philips data does not record EPI so use 2005,1063 fMRIStatusIndication
		strcpy(dataTypeBIDS, "func");
		strcpy(modalityBIDS, "bold");
	} else if ((strstr(seqName, "SS") != NULL) && (strstr(d->scanningSequence, "GR") != NULL)) {
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "T2starw");
		isPart = true;
	} else if ((d->isRealIsPhaseMapHz) && (strstr(seqName, "SS") != NULL) && (strstr(d->scanningSequence, "RM") != NULL)) {
		// https://bids-specification.readthedocs.io/en/stable/04-modality-specific-files/01-magnetic-resonance-imaging-data.html#expressing-the-mr-protocol-intent-for-fieldmaps
		// isRealIsPhaseMapHz for 'Case 3: Direct field mapping'
		// sub-<label>[_ses-<label>][_acq-<label>][_run-<index>]_fieldmap.nii[.gz]
		// sub-<label>[_ses-<label>][_acq-<label>][_run-<index>]_magnitude.nii[.gz]
		isReportEcho = false;
		strcpy(dataTypeBIDS, "fmap");
		if (d->isHasReal)
			strcpy(modalityBIDS, "fieldmap");
		else
			strcpy(modalityBIDS, "magnitude");
	} else if ((strstr(seqName, "SP") != NULL) && (strstr(d->scanningSequence, "GR") != NULL)) {
		// issue 753 need to distinguish different types of phase map see Levitas example B0_DTI_MED_RES
		//  https://bids-specification.readthedocs.io/en/stable/04-modality-specific-files/01-magnetic-resonance-imaging-data.html#case-3-direct-field-mapping
		printWarning("Unable to distinguish Philips fieldmaps: phase difference, two phase/magnitude, direct fieldmapping.");
		isReportEcho = false;
		strcpy(dataTypeBIDS, "fmap");
		if (d->isHasPhase)
			strcpy(modalityBIDS, "phasediff");
		else if (d->echoTrainLength < 2)
			snprintf(modalityBIDS, kDICOMStrLarge - strlen(modalityBIDS), "magnitude%d", d->echoNum);

		if (d->echoTrainLength > 1) {
			if (d->isHasPhase)
				snprintf(modalityBIDS, kDICOMStrLarge - strlen(modalityBIDS), "phase%d", d->echoNum);
			else if (d->isHasImaginary)
				snprintf(modalityBIDS, kDICOMStrLarge - strlen(modalityBIDS), "imaginary%d", d->echoNum);
			else if (d->isHasReal)
				snprintf(modalityBIDS, kDICOMStrLarge - strlen(modalityBIDS), "real%d", d->echoNum);
			else
				snprintf(modalityBIDS, kDICOMStrLarge - strlen(modalityBIDS), "magnitude%d", d->echoNum);
		}
	}
	// add acq-
	char acqStr[kDICOMStrLarge] = "";
	strcat(acqStr, "_acq-");
	int len = strlen(seqName);
	if (len > 0) {
		for (int i = 0; i < len; i++) {
			char ch = seqName[i];
			if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))
				strncat(acqStr, &ch, 1);
		}
	} // len > 0
	len = strlen(d->scanningSequence);
	if (len > 0) {
		for (int i = 0; i < len; i++) {
			char ch = d->scanningSequence[i];
			if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))
				strncat(acqStr, &ch, 1);
		}
	} // len > 0
	len = strlen(d->pulseSequenceName);
	if (len > 0) {
		for (int i = 0; i < len; i++) {
			char ch = d->pulseSequenceName[i];
			if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))
				strncat(acqStr, &ch, 1);
		}
	} // len > 0
	if (d->triggerDelayTime > 1.0) // report post-label delays for MultiPhase ASL
		snprintf(acqStr + strlen(acqStr), kDICOMStrLarge - strlen(acqStr), "t%d", (int)roundf(d->triggerDelayTime));
	if (d->accelFactPE > 1.0) // n.b. Philips can have fractional sense, so multiply by 10 so x2.3 -> "p23"
		snprintf(acqStr + strlen(acqStr), kDICOMStrLarge - strlen(acqStr), "p%d", (int)round(10.0 * d->accelFactPE));
	if (d->CSA.multiBandFactor > 1)
		snprintf(acqStr + strlen(acqStr), kDICOMStrLarge - strlen(acqStr), "m%d", (int)round(d->CSA.multiBandFactor));
	// snprintf(acqStr + strlen(acqStr), kDICOMStrLarge - strlen(acqStr), "s%ld", d->seriesNum);
	strcat(suffixBIDS, acqStr);
	// add run
	if (isAddSeriesToRun)
		snprintf(suffixBIDS + strlen(suffixBIDS), kDICOMStrLarge - strlen(suffixBIDS), "_run-%ld", d->seriesNum);
	// add echo
	if (isReportEcho)
		if ((d->echoNum > 1) || ((d->isMultiEcho) && (d->echoNum > 0)))
			snprintf(suffixBIDS + strlen(suffixBIDS), kDICOMStrLarge - strlen(suffixBIDS), "_echo-%d", d->echoNum);
	// add part
	if (isPart) {
		if (d->isHasPhase)
			strcat(suffixBIDS, "_part-phase");
		if (d->isHasMagnitude)
			strcat(suffixBIDS, "_part-mag");
	}
	// finish suffix
	if (strlen(modalityBIDS) > 0) {
		strcat(suffixBIDS, "_");
		strcat(suffixBIDS, modalityBIDS);
	}
	// if ((isVerbose > 0) || (strlen(dataTypeBIDS) < 1))
	if (isVerbose > 0)
		printf("::autoBids:Philips pulseSeq:'%s' scanSeq:'%s' seqVariant:'%s'\n",
			   d->pulseSequenceName, d->scanningSequence, d->sequenceVariant);
	if (isDerived)
		strcpy(dataTypeBIDS, "derived");
} // setBidsPhilips()

void setBidsGE(struct TDICOMdata *d, int nConvert, int isVerbose, const char *filename) {
	char seqName[kDICOMStrLarge] = "";
	strcat(seqName, d->phaseEncodingDirectionDisplayedUIH); // prefer InternalPulseSequenceName (0019,109e)
	if (strlen(seqName) < 1)								// fall back PulseSequenceName (0019,109c)
		strcat(seqName, d->pulseSequenceName);
	char *dataTypeBIDS = d->CSA.bidsDataType;
	strcpy(dataTypeBIDS, "");
	char *suffixBIDS = d->CSA.bidsEntitySuffix;
	strcpy(suffixBIDS, "");
	char modalityBIDS[kDICOMStrLarge] = ""; // T1w, bold, dwi
	bool isDirLabel = false;				// report phase encoding direction
	bool isDerived = d->isDerived;			// report phase encoding direction
	bool isAddSeriesToRun = true;
	bool isReportEcho = true; // fieldmaps do not include _echo-
	bool isPart = false;
	bool isEPSE = strstr(d->scanningSequence, "EP\\SE") != NULL;
	bool isEPGR = strstr(d->scanningSequence, "EP\\GR") != NULL;
	bool isGR = isEPGR || (strstr(seqName, "GRE"));

#ifdef myReadGeProtocolBlock
	// research mode EP\RM does not discriminate between SE and GE (EP\SE and EP||GR)
	// solution: check procedureStepDescription
	// if (strstr(d->scanningSequence, "EP\\RM")) {
	reportProtocolBlockGE(d, filename, isVerbose);
	if (strstr(d->procedureStepDescription, "Gradient Echo")) {
		isGR = true;
		if (strstr(d->scanningSequence, "EP\\RM"))
			isEPGR = true;
	}
	if (strstr(d->procedureStepDescription, "Spin Echo")) {
		if (strstr(d->scanningSequence, "EP\\RM"))
			isEPSE = true;
	}
#endif
	if (((d->xyzDim[3] < 2) && (nConvert < 4)) || (d->isLocalizer)) {
		strcpy(dataTypeBIDS, "discard");
		strcpy(modalityBIDS, "localizer");
	} else if (strstr(d->seriesDescription, "3 Plane Loc")) {
		strcpy(dataTypeBIDS, "discard");
		strcpy(modalityBIDS, "localizer");
		isReportEcho = false;
	} else if ((d->isRealIsPhaseMapHz) || (strstr(seqName, "B0map")) || (strstr(d->pulseSequenceName, "3db0map"))) {
		// case sensitivity: B0Map vs 3db0map
		isReportEcho = false;
		isAddSeriesToRun = false;
		strcpy(dataTypeBIDS, "fmap");
		strcpy(modalityBIDS, "magnitude");
		if (d->isRealIsPhaseMapHz)
			strcpy(modalityBIDS, "fieldmap");
	} else if ((d->isMultiEcho) && (!isEPGR) && (isGR)) {
		// detect EFGRE3D "STAGE 24" sequence, see 7T 29.1 example
		//  not sure if STAGE is always multiecho: strstr(d->seriesDescription, "STAGE")
		//  bids validator 8/2023 complains about multi-echo T2star
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "T2starw");
		isPart = true;
	} else if (strcmp(seqName, "EFGRE3D") == 0) {
		// 3D gradient echo
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "T1w");
	} else if (strstr(seqName, "3dradial") && strstr(d->scanningSequence, "GR\\IR")) {
		// Silenz anatomical
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "T1w");

	} else if (strstr(seqName, "FSE")) {
		//"3DFSE" or "FSE" fast spin echo
		strcpy(dataTypeBIDS, "anat");
		if (strstr(d->scanningSequence, "IR"))
			strcpy(modalityBIDS, "FLAIR");
		else {
			// GE FSE PD/T2 split. Threshold moves 40ms -> 45ms with the unified helper.
			int w = MRWeightingGuess(d, true, false);
			if (w == kMRWeightingT2)
				strcpy(modalityBIDS, "T2w");
			else
				strcpy(modalityBIDS, "PDw"); // PD or Unknown — preserves legacy TE=0 -> PDw default
		}
		// BIDS validator does not allow "_echo-2", rather PDw/T2w
		isReportEcho = false;
	} else if ((strcmp(seqName, "2DFAST") == 0) && (strstr(d->seriesDescription, "STAR"))) {
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "T2starw");
		isPart = true;
	} else if (strstr(seqName, "asl")) {
		// GE-positive ASL evidence: PSD name contains "asl".
		// Audit 2026-06-07: the historical `d->acquisitionContrast ==
		// kMRWeightingPerfusion` OR-term was dropped — DICOM (0008,9209)
		// PERFUSION also covers DSC/DCE, so it can't be a standalone ASL
		// signal. Bare AC=PERFUSION falls through to
		// setBidsFromAcquisitionContrast which routes it to Unknown.
		strcpy(dataTypeBIDS, "perf");
		strcpy(modalityBIDS, "asl");
	} else if (((isEPSE) && (!d->isDiffusion)) || ((strstr(d->seriesDescription, "fieldmap")) && (strstr(seqName, "EPI")))) {
		// this is typically just a EP\SE b=0 DWI scan, so we need to rely on series description
		// https://bids-specification.readthedocs.io/en/stable/04-modality-specific-files/01-magnetic-resonance-imaging-data.html#case-4-multiple-phase-encoded-directions-pepolar
		strcpy(dataTypeBIDS, "fmap");
		strcpy(modalityBIDS, "epi");
		isDirLabel = true;
	} else if (strstr(seqName, "LoopingStar")) {
		// silent fMRI
		d->is3DAcq = true; // bold without slicetiming
		strcpy(dataTypeBIDS, "func");
		strcpy(modalityBIDS, "bold");
	} else if (isEPGR) {
		// n.b. test BEFORE fieldmap to detect EPI
		strcpy(dataTypeBIDS, "func");
		strcpy(modalityBIDS, "bold");
		isDirLabel = true;
	} else if ((strstr(seqName, "EPI")) && (d->isDiffusion)) {
		// nb Gradient Echo images can report b=0: scanSeq:'EP\GR' seqName:'29.1 fMRI/DTI' stepDesc:'29.1 fMRI/DTI'
		strcpy(dataTypeBIDS, "dwi");
		strcpy(modalityBIDS, "dwi");
		isDirLabel = true;
	} else if (strstr(seqName, "tof")) {
		strcpy(dataTypeBIDS, "anat");
		strcpy(modalityBIDS, "angio");
	}
	if ((strstr(d->scanningSequence, "EP\\SE")) || (strstr(d->scanningSequence, "EP\\RM")))
		isDirLabel = true;
	// add _acq-
	char acqStr[kDICOMStrLarge] = "";
	strcat(acqStr, "_acq-");
	// ScanningSequence discriminates tagged and untagged ASL (RM vs RMIR)
	int len = strlen(seqName);
	if (len > 0) {
		for (int i = 0; i < len; i++) {
			char ch = seqName[i];
			if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))
				strncat(acqStr, &ch, 1);
			// if (isdigit(ch)) break; // do not use, unlike Siemens digit can come at start 3DFSE or end EFGRE3D
		}
	} // len > 0
	if (d->accelFactPE > 1) // if in-plane acceleration
		snprintf(acqStr + strlen(acqStr), kDICOMStrLarge - strlen(acqStr), "p%d", (int)round(d->accelFactPE));
	if (d->CSA.multiBandFactor > 1) // if multiband
		snprintf(acqStr + strlen(acqStr), kDICOMStrLarge - strlen(acqStr), "m%d", (int)round(d->CSA.multiBandFactor));
	// snprintf(acqStr + strlen(acqStr), kDICOMStrLarge - strlen(acqStr), "s%ld", d->seriesNum);
	if (strlen(acqStr) > 4)
		strcat(suffixBIDS, acqStr);
	// add _dir-
	if (isDirLabel) {
		char dirLabel[kDICOMStrLarge] = "_dir-";
		if (d->phaseEncodingRC == 'C') {
			if (d->phaseEncodingGE == kGE_PHASE_ENCODING_POLARITY_UNFLIPPED)
				strcat(dirLabel, "AP");
			else
				strcat(dirLabel, "PA");
		} else {
			if (d->phaseEncodingGE == kGE_PHASE_ENCODING_POLARITY_UNFLIPPED)
				strcat(dirLabel, "LR");
			else
				strcat(dirLabel, "RL");
		}
		strcat(suffixBIDS, dirLabel);
	}
	// add run
	if (isAddSeriesToRun)
		snprintf(suffixBIDS + strlen(suffixBIDS), kDICOMStrLarge - strlen(suffixBIDS), "_run-%ld", d->seriesNum);
	// add _echo-
	if (isReportEcho)
		if ((d->echoNum > 1) || ((d->isMultiEcho) && (d->echoNum > 0)))
			snprintf(suffixBIDS + strlen(suffixBIDS), kDICOMStrLarge - strlen(suffixBIDS), "_echo-%d", d->echoNum);
	// add part
	if (isPart) {
		if (d->isHasImaginary)
			strcat(suffixBIDS, "_part-imag");
		if (d->isHasReal)
			strcat(suffixBIDS, "_part-real");
		if (d->isHasPhase)
			strcat(suffixBIDS, "_part-phase");
		if (d->isHasMagnitude)
			strcat(suffixBIDS, "_part-mag");
	}
	// finish suffix
	if (strlen(modalityBIDS) > 0) {
		strcat(suffixBIDS, "_");
		strcat(suffixBIDS, modalityBIDS);
	}
	if ((isVerbose > 0) || (strlen(dataTypeBIDS) < 1))
		printf("::autoBids:GE usedSeqName:'%s' seqName:'%s' internalSeqName:'%s' seriesDesc:'%s' scanSeq:'%s' stepDesc:'%s' bidsData:'%s' bidsSuffix:'%s'\n",
			   seqName, d->pulseSequenceName, d->phaseEncodingDirectionDisplayedUIH, d->seriesDescription, d->scanningSequence, d->procedureStepDescription, dataTypeBIDS, suffixBIDS);
	if (isDerived)
		strcpy(dataTypeBIDS, "derived");
} // setBidsGE()

bool setBids(struct TDICOMdata *d, const char *filename, int nConvert, int isVerbose) {
	if (d->modality == kMODALITY_PT) {
		// BIDS-PET (BEP009, stable since BIDS 1.5): datatype dir is lowercase
		// "pet" and the suffix is "_pet" (lowercase, leading underscore — the
		// convention both the BidsGuess consumer in reproinx and the -f %h
		// filename builder at ~L5054 expect). The prior "PET"/"PET" produced an
		// uppercase "PET/" dir and a separator-less "<sub>_<ses>PET" filename,
		// which the BIDS validator rejects (NOT_INCLUDED). CT below uses the
		// same lowercase `ct`/`_ct` forms — the BEP-024 datatype/suffix naming
		// is stable even though the full BEP isn't ratified. (reproinx's
		// _BIDS_DATATYPES allowlist still omits "ct", so under -f %H CT stays in
		// Unknown/ — that's a separate reproinx-side decision, unchanged here.)
		strcpy(d->CSA.bidsDataType, "pet");
		strcpy(d->CSA.bidsEntitySuffix, "_pet");
		return true;
	}
	if (d->modality == kMODALITY_CT) {
		strcpy(d->CSA.bidsDataType, "ct");
		strcpy(d->CSA.bidsEntitySuffix, "_ct");
		return true;
	}
	if (d->manufacturer == kMANUFACTURER_SIEMENS)
		setBidsSiemens(d, nConvert, isVerbose, filename);
	if (d->manufacturer == kMANUFACTURER_PHILIPS)
		setBidsPhilips(d, nConvert, isVerbose);
	if (d->manufacturer == kMANUFACTURER_GE)
		setBidsGE(d, nConvert, isVerbose, filename);
	// Vendor-agnostic refinement (DWI derivative override + task / acq / dir
	// fallbacks). Sources: ProtocolName + SeriesDescription. See BIDS-Manager
	// `sequence_dict.py` for the canonical patterns.
	setBidsHeuristics(d);
	// DICOM-standard fallback: if vendor cascade + heuristics produced no
	// dataType, fall back to AcquisitionContrast. See
	// setBidsFromAcquisitionContrast() for the safety rationale (only fires on
	// the empty-classification case so existing vendor decisions are honoured).
	if (d->CSA.bidsDataType[0] == '\0')
		setBidsFromAcquisitionContrast(d);
	// %h/%H drop name postfixes, so Dixon outputs need their own entity (issue 1038); no-op for "" or an existing rec-
	bidsInsertEntity(d->CSA.bidsEntitySuffix, "rec", kDixonRec[d->dixonType], sizeof(d->CSA.bidsEntitySuffix));
	return ((!strstr(d->CSA.bidsDataType, "discard")) && (!strstr(d->CSA.bidsDataType, "derived")));
	// printf("%s\\%s\n", d->CSA.bidsDataType, d->CSA.bidsEntitySuffix);
}

void sliceTimingGE(struct TDICOMdata *d, const char *filename, struct TDCMopts opts, struct nifti_1_header *hdr, struct TDCMsort *dcmSort, struct TDICOMdata *dcmList) {
	// we can often read GE slice timing from TriggerTime (0018,1060) or RTIA Timer (0021,105E)
	//  if both of these methods fail, we can often guess based on slice order stored in the Private Protocol Data Block (0025,101B)
	//  this is referred to as "rescue" as we only know the TR, not the TA. So assumes continuous scans with no gap
	if (d->manufacturer != kMANUFACTURER_GE)
		return;
	if ((d->is3DAcq) || (d->isLocalizer) || (hdr->dim[4] < 2))
		return; // no need for slice times
	if (hdr->dim[3] < 2)
		return;
	if ((d->protocolBlockStartGE < 128) || (d->protocolBlockLengthGE < 10)) {
		d->CSA.sliceTiming[0] = -1;
		printWarning("Unable to determine GE Slice timing, no Protocol Data Block GE (0025,101B): %s\n", filename);
		return;
	}
	if (strlen(d->softwareVersions) < 10) { // issue838
		d->CSA.sliceTiming[0] = -1;
		printWarning("Unable to determine GE Slice timing, invalid SoftwareVersions (0018,1020): %s\n", filename);
		return;
	}
	// start version check:
	float geMajorVersion = 0;
	int geMajorVersionInt = 0, geMinorVersionInt = 0, geReleaseVersionInt = 0;
	char geVersionPrefix[3] = "";
	bool is27r3 = false;
	readSoftwareVersionsGE(d->softwareVersions, opts.isVerbose, geVersionPrefix, &geMajorVersion, &geMajorVersionInt, &geMinorVersionInt, &geReleaseVersionInt, &is27r3);
	// readSoftwareVersionsGE(&geMajorVersion);
	/*
	//used for oldSliceTimingGE
	if (!opts.isIgnorex0021x105E) {
		if ((geMajorVersionInt >= 28) && (d->CSA.sliceTiming[0] >= 0.0)) {
			//if (opts.isVerbose > 1)
			printMessage("GEversion %.1f, slice timing from DICOM (0021,105E).\n", geMajorVersion);
			return; //trust slice timings for versions > 27, see issue 336
		}
	}*/
	// end: version check
	if ((d->maxEchoNumGE > 0) && (d->internalepiVersionGE != 2)) // GE non-Diffusion only
		printWarning("GE sequence with %d echoes. See issue 359\n", d->maxEchoNumGE);
	if ((d->protocolBlockStartGE < 1) || (d->protocolBlockLengthGE < 19))
		return;
#ifdef myReadGeProtocolBlock
	// GE final desperate attempt to determine slice order
	//  GE does not provide a good estimate for TA: here we use TR, which will be wrong for sparse designs
	//  Also, unclear what happens if slice order is flipped
	//  Therefore, we warning the user that we are guessing
	int viewOrderGE = -1;
	int sliceOrderGE = -1;
	int mbAccel = -1;
	int nSlices = -1;
	float groupDelay = 0.0;
	char seqStr[kDICOMStrLarge] = "";
	char ioptGE[3000] = "";
	// printWarning("Using GE Protocol Data Block for BIDS data (beware: new feature)\n");
	int ok = geProtocolBlock(filename, d->protocolBlockStartGE, d->protocolBlockLengthGE, 0, &sliceOrderGE, &viewOrderGE, &mbAccel, &nSlices, &groupDelay, ioptGE, seqStr);
	if (ok != EXIT_SUCCESS) {
		d->CSA.sliceTiming[0] = -1;
		printWarning("Unable to estimate slice times: issue decoding GE protocol block.\n");
		return;
	}
	mbAccel = max(mbAccel, 1);
	if (nSlices != hdr->dim[3]) // redundant with locationsInAcquisition check?
		printWarning("Missing DICOMs, number of slices estimated (%d) differs from Protocol Block (0025,101B) report (%d).\n", hdr->dim[3], nSlices);
	d->CSA.multiBandFactor = max(d->CSA.multiBandFactor, mbAccel);
	bool isInterleaved = true;
	groupDelay *= 1000.0; // sec -> ms
	//
	// Estimate GE Slice Time only for EPI Multi-Phase (epi) or EPI fMRI/BrainWave (epiRT)
	//
	// BrainWave (epiRT)
	if (d->epiVersionGE >= kGE_EPI_PEPOLAR_FWD)
		printWarning("GE ABCD pepolar research sequence handling is experimental\n"); //
	else if ((d->epiVersionGE == 1) || (strstr(ioptGE, "FMRI") != NULL)) {			  //-1 = not epi, 0 = epi, 1 = epiRT
		isInterleaved = (sliceOrderGE != 0);
		d->epiVersionGE = 1;
		d->internalepiVersionGE = 1; // 'EPI'(gradient echo)/'EPI2'(spin echo)
		if (!isSameFloatGE(groupDelay, d->groupDelay))
			printWarning("With epiRT (i.e. FMRI option), Group delay reported in private tag (0043,107C = %g) and Protocol Block (0025,101B = %g) differ.\n", d->groupDelay, groupDelay);
	}
	// EPI Multi-Phase (epi)
	else if ((d->epiVersionGE == 0) || (strstr(ioptGE, "MPh") != NULL)) { //-1 = not epi, 0 = epi, 1 = epiRT
		d->epiVersionGE = 0;
		d->internalepiVersionGE = 1; // 'EPI'(gradient echo)/'EPI2'(spin echo)
		if (groupDelay > 0) {
			d->TR += groupDelay;
			d->groupDelay = groupDelay;
		}
		// EPI Multi-Phase (epi) with Variable Delays (Unsupported)
		if (groupDelay < -0.5) {
			printWarning("SliceTiming Unsupported: GE Multi-Phase EPI with Variable Delays\n");
			d->CSA.sliceTiming[0] = -1;
			return;
		}
	}
	// Diffusion (see issue 635)
	else if ((d->epiVersionGE == 2) || (d->internalepiVersionGE == 2) || (strstr(ioptGE, "DIFF") != NULL)) {
		// diffusion gradient cycling OFF
		if (opts.diffCyclingModeGE >= 0)
			d->diffCyclingModeGE = opts.diffCyclingModeGE;
		if ((d->diffCyclingModeGE == kGE_DIFF_CYCLING_SPOFF) || (d->diffCyclingModeGE == kGE_DIFF_CYCLING_OFF))
			is27r3 = false;
		else if (d->diffCyclingModeGE == kGE_DIFF_CYCLING_ALLTR) {
			printWarning("Unable to compute slice times for GE Diffusion:Cycling\n");
			d->CSA.sliceTiming[0] = -1.0;
			return;
		}
		// TO DO: support 2TR/3TR cycling mode
		else if (d->diffCyclingModeGE == kGE_DIFF_CYCLING_2TR) {
			printWarning("Unable to compute slice times for GE Diffusion:2TR-Cycling\n");
			d->CSA.sliceTiming[0] = -1.0;
			return;
		} else if (d->diffCyclingModeGE == kGE_DIFF_CYCLING_3TR) {
			printWarning("Unable to compute slice times for GE Diffusion:3TR-Cyclin\n");
			d->CSA.sliceTiming[0] = -1.0;
			return;
		} else {
			printWarning("Unable to compute slice times for GE Diffusion\n");
			d->CSA.sliceTiming[0] = -1.0;
			return;
		}
	}
	// Others (Unsupported)
	else {
		printWarning("Unable to compute slice times for this GE dataset\n");
		d->CSA.sliceTiming[0] = -1.0;
		return;
	}
	if (opts.isVerbose > 1) {
		printMessage("GEiopt: %s, groupDelay (%g), internalepiVersionGE (%d), epiVersionGE(%d)\n", ioptGE, groupDelay, d->internalepiVersionGE, d->epiVersionGE);
		printMessage("GEversion %s%.1f_R0%d, TRms %g, interleaved %d, multiband %d, groupdelayms %g\n", geVersionPrefix, geMajorVersion, geReleaseVersionInt, d->TR, isInterleaved, d->CSA.multiBandFactor, d->groupDelay);
	}
	sliceTimeGE(d, d->CSA.multiBandFactor, hdr->dim[3], d->TR, isInterleaved, geMajorVersion, is27r3, d->groupDelay);
	sliceTimingGE_Testx0021x105E(d, opts, hdr, dcmSort, dcmList);
#endif
} // sliceTimingGE()

void reverseSliceTiming(struct TDICOMdata *d, int verbose, int nSL) {
	if ((d->CSA.protocolSliceNumber1 == 0) || ((d->CSA.protocolSliceNumber1 == 1)))
		return; // slices not flipped
	if (d->is3DAcq)
		return; // no need for slice times
	if (d->CSA.sliceTiming[0] < 0.0)
		return; // no slice times
	if (nSL > kMaxEPI3D)
		return;
	if (nSL < 2)
		return;
	if (verbose)
		printMessage("Slices were spatially flipped, so slice times are flipped\n");
	d->CSA.protocolSliceNumber1 = 0;
	float sliceTiming[kMaxEPI3D];
	for (int i = 0; i < nSL; i++)
		sliceTiming[i] = d->CSA.sliceTiming[i];
	for (int i = 0; i < nSL; i++)
		d->CSA.sliceTiming[i] = sliceTiming[(nSL - 1) - i];
}

int sliceTimingSiemens2D(struct TDCMsort *dcmSort, struct TDICOMdata *dcmList, struct nifti_1_header *hdr, int verbose, const char *filename, int nConvert) {
	// only for Siemens 2D images, use acquisitionTime
	uint64_t indx0 = dcmSort[0].indx; // first volume
	if (!(dcmList[indx0].manufacturer == kMANUFACTURER_SIEMENS))
		return 0;
	if (dcmList[indx0].is3DAcq)
		return 0; // no need for slice times
	if (dcmList[indx0].CSA.sliceTiming[0] >= 0.0)
		return 0; // slice times calculated
	if (dcmList[indx0].CSA.mosaicSlices > 1)
		return 0;
	if (nConvert != (hdr->dim[3] * hdr->dim[4]))
		return 0;
	if (hdr->dim[3] > (kMaxEPI3D - 1))
		return 0;
	int nZero = 0; // infer multiband: E11C may not populate kPATModeText
	uint64_t indxFirst = indx0; // earliest (AcquisitionDate, AcquisitionTime); missing dates are 0 so time alone decides
	for (int v = 0; v < hdr->dim[3]; v++) {
		dcmList[indx0].CSA.sliceTiming[v] = dcmList[dcmSort[v].indx].acquisitionTime; // nb format is HHMMSS we need to handle midnight-crossing and convert to ms, see checkSliceTiming()
		if (dcmList[indx0].CSA.sliceTiming[v] == dcmList[indx0].CSA.sliceTiming[0])
			nZero++;
		struct TDICOMdata *dv = &dcmList[dcmSort[v].indx];
		struct TDICOMdata *df = &dcmList[indxFirst];
		if ((dv->acquisitionDate < df->acquisitionDate) || ((dv->acquisitionDate == df->acquisitionDate) && (dv->acquisitionTime < df->acquisitionTime)))
			indxFirst = dcmSort[v].indx;
	}
	if ((dcmList[indx0].CSA.multiBandFactor < 2) && (nZero > 1))
		dcmList[indx0].CSA.multiBandFactor = nZero;
	// issue 1039: interleaved slices mean instance 1 need not be acquired first; report the
	// earliest slice (and its date) so AcquisitionTime is the origin of SliceTiming. A date change
	// within the 12h sanity bound can only be midnight, so no calendar math; corrupt values are ignored.
	double secAdvance = dicomTimeToSec(dcmList[indx0].acquisitionTime) - dicomTimeToSec(dcmList[indxFirst].acquisitionTime);
	if (dcmList[indxFirst].acquisitionDate != dcmList[indx0].acquisitionDate)
		secAdvance += 86400.0;
	if ((dcmList[indxFirst].acquisitionTime > 0.0) && (secAdvance > 0.0) && (secAdvance < 43200.0)) {
		dcmList[indx0].acquisitionDate = dcmList[indxFirst].acquisitionDate;
		dcmList[indx0].acquisitionTime = dcmList[indxFirst].acquisitionTime;
	}
	return 1;
}

void rescueSliceTimingSiemens(struct TDICOMdata *d, int verbose, int nSL, const char *filename) {
	if (d->is3DAcq)
		return; // no need for slice times
	if (d->CSA.multiBandFactor > 1)
		return; // pattern of multiband slice order unknown
	if (d->CSA.sliceTiming[0] >= 0.0)
		return; // slice times calculated
	if (d->CSA.mosaicSlices < 2)
		return; // 20190807 E11C 2D (not mosaic) files do not report mosaicAcqTimes or multi-band factor.
	if (nSL < 2)
		return;
	if ((d->manufacturer != kMANUFACTURER_SIEMENS) || (d->CSA.SeriesHeader_offset < 1) || (d->CSA.SeriesHeader_length < 1))
		return;
#ifdef myReadAsciiCsa
	float shimSetting[8];
	char protocolName[kDICOMStrLarge], fmriExternalInfo[kDICOMStrLarge], coilID[kDICOMStrLarge], consistencyInfo[kDICOMStrLarge], coilElements[kDICOMStrLarge], pulseSequenceDetails[kDICOMStrLarge], wipMemBlock[kDICOMStrExtraLarge];
	TCsaAscii csaAscii;
	siemensCsaAscii(filename, &csaAscii, d->CSA.SeriesHeader_offset, d->CSA.SeriesHeader_length, shimSetting, coilID, consistencyInfo, coilElements, pulseSequenceDetails, fmriExternalInfo, protocolName, wipMemBlock);
	int ucMode = csaAscii.ucMode;
	if ((ucMode < 1) || (ucMode == 3) || (ucMode > 4))
		return;
	float trSec = d->TR / 1000.0;
	float delaySec = csaAscii.delayTimeInTR / 1000000.0;
	float taSec = trSec - delaySec;
	float sliceTiming[kMaxEPI3D];
	for (int i = 0; i < nSL; i++)
		sliceTiming[i] = i * taSec / nSL * 1000.0; // expected in ms
	if (ucMode == 1)							   // asc
		for (int i = 0; i < nSL; i++)
			d->CSA.sliceTiming[i] = sliceTiming[i];
	if (ucMode == 2) // desc
		for (int i = 0; i < nSL; i++)
			d->CSA.sliceTiming[i] = sliceTiming[(nSL - 1) - i];
	if (ucMode == 4) {				 // int
		int oddInc = 0;				 // for slices 1,3,5
		int evenInc = (nSL + 1) / 2; // for 4 slices 0,1,2,3 we will order [2,0,3,1] for 5 slices [0,3,1,4,2]
		if (nSL % 2 == 0) {			 // Siemens interleaved for acquisitions with odd number of slices https://www.mccauslandcenter.sc.edu/crnl/tools/stc
			oddInc = evenInc;
			evenInc = 0;
		}
		for (int i = 0; i < nSL; i++) {
			if (i % 2 == 0) { // odd slice 1,3,etc [indexed from 0]!
				d->CSA.sliceTiming[i] = sliceTiming[oddInc];
				// printf("%d %d\n", i, oddInc);
				oddInc += 1;
			} else { // even slice
				d->CSA.sliceTiming[i] = sliceTiming[evenInc];
				// printf("%d %d %d\n", i, evenInc, nSL);
				evenInc += 1;
			}
		}
	} // if ucMode == 3 int
	// dicm2nii provides sSliceArray.ucImageNumb - similar to protocolSliceNumber1
	// if asc_header(s, 'sSliceArray.ucImageNumb'), t = t(nSL:-1:1); end % rev-num
#endif
}

void sliceTimingUIH(struct TDCMsort *dcmSort, struct TDICOMdata *dcmList, struct nifti_1_header *hdr, int verbose, const char *filename, int nConvert) {
	uint64_t indx0 = dcmSort[0].indx; // first volume
	if (!(dcmList[indx0].manufacturer == kMANUFACTURER_UIH))
		return;
	if (nConvert != (hdr->dim[3] * hdr->dim[4]))
		return;
	if (hdr->dim[3] > (kMaxEPI3D - 1))
		return;
	if (hdr->dim[4] < 2)
		return;
	for (int v = 0; v < hdr->dim[3]; v++)
		dcmList[indx0].CSA.sliceTiming[v] = dcmList[dcmSort[v].indx].acquisitionTime; // nb format is HHMMSS we need to handle midnight-crossing and convert to ms, see checkSliceTiming()
}

/*
void oldSliceTimingGE(struct TDCMsort *dcmSort,struct TDICOMdata *dcmList, struct nifti_1_header * hdr, int verbose, const char * filename, int nConvert) {
	//GE check slice timing >>>
	uint64_t indx0 = dcmSort[0].indx; //first volume
	if (!(dcmList[indx0].manufacturer == kMANUFACTURER_GE)) return;
	bool GEsliceTiming_x0018x1060 = false;
	if ((hdr->dim[3] < (kMaxEPI3D-1)) && (hdr->dim[3] > 1) && (hdr->dim[4] > 1)) {
		//GE: 1st method for "epi" PSD
		//0018x1060 is defined in msec: http://dicomlookup.com/lookup.asp?sw=Tnumber&q=(0018,1060)
		//as of 20190704 dcm2niix expects sliceTiming to be encoded in msec for all vendors
		GEsliceTiming_x0018x1060 = true;
		for (int v = 0; v < hdr->dim[3]; v++) {
			if (dcmList[dcmSort[v].indx].CSA.sliceTiming[0] < 0)
				GEsliceTiming_x0018x1060 = false;
				dcmList[indx0].CSA.sliceTiming[v] = dcmList[dcmSort[v].indx].CSA.sliceTiming[0]; //ms 20190704
				//dcmList[indx0].CSA.sliceTiming[v] = dcmList[dcmSort[v].indx].CSA.sliceTiming[0] / 1000.0; //ms -> sec prior to 20190704
		}
		//printMessage(">>>>Reading GE slice timing from 0018,1060\n");
		//0018,1060 provides time at end of acquisition, not start...
		if (GEsliceTiming_x0018x1060) {
			float minT = dcmList[indx0].CSA.sliceTiming[0];
			float maxT = minT;
			for (int v = 0; v < hdr->dim[3]; v++)
				if (dcmList[indx0].CSA.sliceTiming[v] < minT)
					minT = dcmList[indx0].CSA.sliceTiming[v];
			for (int v = 0; v < hdr->dim[3]; v++)
				if (dcmList[indx0].CSA.sliceTiming[v] > maxT)
					maxT = dcmList[indx0].CSA.sliceTiming[v];
			for (int v = 0; v < hdr->dim[3]; v++)
				dcmList[indx0].CSA.sliceTiming[v] = dcmList[indx0].CSA.sliceTiming[v] - minT;
			if (isSameFloatGE(minT, maxT)) {
				//ABCD simulated GE DICOMs do not populate 0018,1060 correctly
				GEsliceTiming_x0018x1060 = false;
				dcmList[indx0].CSA.sliceTiming[0] = -1.0; //no valid slice times
			}
		} //adjust: first slice is time = 0.0
	} //GE slice timing from 0018,1060
	if ((!GEsliceTiming_x0018x1060) && (hdr->dim[3] < (kMaxEPI3D-1)) && (hdr->dim[3] > 1) && (hdr->dim[4] > 1)) {
		//printMessage(">>>>Reading GE slice timing from epiRT (0018,1060 did not work)\n");
		//GE: 2nd method for "epiRT" PSD
		//ignore bogus values of first volume https://neurostars.org/t/getting-missing-ge-information-required-by-bids-for-common-preprocessing/1357/6
		// this necessarily requires at last two volumes, hence dim[4] > 1
		int j = hdr->dim[3];
		//since first volume is bogus, we define the volume start time as the first slice in the second volume
		float minTime = dcmList[dcmSort[j].indx].rtia_timerGE;
		float maxTime = minTime;
		for (int v = 0; v < hdr->dim[3]; v++) {
			if (dcmList[dcmSort[v+j].indx].rtia_timerGE < minTime)
				minTime = dcmList[dcmSort[v+j].indx].rtia_timerGE;
			if (dcmList[dcmSort[v+j].indx].rtia_timerGE > maxTime)
				maxTime = dcmList[dcmSort[v+j].indx].rtia_timerGE;
		}
		//compare all slice times in 2nd volume to start time for this volume
		if (maxTime != minTime) {
			double scale2Sec = 1.0;
			if (dcmList[indx0].TR > 0.0) { //issue 286: determine units for rtia_timerGE
				//See https://github.com/rordenlab/dcm2niix/tree/master/GE
				// Nikadon's DV24 data stores RTIA Timer as seconds, issue 286 14_LX uses 1/10,000 sec
				// The slice timing should always be less than the TR (which is in ms)
				// Below we assume 1/10,000 of a sec if slice time is >90% and less than <100% of a TR
				// Will not work for sparse designs, but slice timing inappropriate for those datasets
				float maxSliceTimeFrac = (maxTime-minTime) / dcmList[indx0].TR; //should be slightly less than 1.0
				if ((maxSliceTimeFrac > 9.0) && (maxSliceTimeFrac < 10))
					scale2Sec = 1.0 / 10000.0;
				//printMessage(">> %g %g %g\n", maxSliceTimeFrac, scale2Sec, dcmList[indx0].TR);
			}
			double scale2ms = scale2Sec * 1000.0; //20190704: convert slice timing values to ms for all vendors
			for (int v = 0; v < hdr->dim[3]; v++)
				dcmList[indx0].CSA.sliceTiming[v] = (dcmList[dcmSort[v+j].indx].rtia_timerGE - minTime) * scale2ms;
			dcmList[indx0].CSA.sliceTiming[hdr->dim[3]] = -1;
			//detect multi-band
			int nZero = 0;
			for (int v = 0; v < hdr->dim[3]; v++)
				if (isSameFloatGE(dcmList[indx0].CSA.sliceTiming[hdr->dim[3]], 0.0))
					nZero ++;
			if ((nZero > 1) && (nZero < hdr->dim[3]) && ((hdr->dim[3] % nZero) == 0))
				dcmList[indx0].CSA.multiBandFactor = nZero;
			//report times
			if (verbose > 0) {
				printMessage("GE slice timing (sec)\n");
				printMessage("\tTime\tX\tY\tZ\tInstance\n");
				for (int v = 0; v < hdr->dim[3]; v++) {
					if (v == (hdr->dim[3]-1))
						printMessage("...\n");
					if ((v < 4) || (v == (hdr->dim[3]-1)))
						printMessage("\t%g\t%g\t%g\t%g\t%d\n", dcmList[indx0].CSA.sliceTiming[v] / 1000.0, dcmList[dcmSort[v+j].indx].patientPosition[1], dcmList[dcmSort[v+j].indx].patientPosition[2], dcmList[dcmSort[v+j].indx].patientPosition[3], dcmList[dcmSort[v+j].indx].imageNum);
				} //for v
			} //verbose > 1
		} //if maxTime != minTIme
	} //GE slice timing from 0021,105E
} //oldSliceTimingGE()
*/

int sliceTimingCore(struct TDCMsort *dcmSort, struct TDICOMdata *dcmList, struct nifti_1_header *hdr, int verbose, const char *filename, int nConvert, struct TDCMopts opts) {
	int sliceDir = 0;
	if (hdr->dim[3] < 2)
		return sliceDir;
	// uint64_t indx0 = dcmSort[0].indx;
	// uint64_t indx1 = dcmSort[1].indx;
	struct TDICOMdata *d0 = &dcmList[dcmSort[0].indx];
	uint64_t indx1 = dcmSort[0].indx;
	if (nConvert > 1) // use 2nd volume as CMRR bug can create bogus slice timing in first volume
		indx1 = dcmSort[1].indx;
	struct TDICOMdata *d1 = &dcmList[indx1];
	// Issue #1015: dim[3] > kMaxEPI3D (high-slice-count CT etc.) must still reach
	// headerDcm2Nii2() below so sliceDir and the final sform/qform are computed.
	// The slice-timing helpers each guard their own kMaxEPI3D writes.
	if (hdr->dim[3] <= kMaxEPI3D) {
		// oldSliceTimingGE(dcmSort, dcmList, hdr, verbose, filename, nConvert);
		sliceTimingUIH(dcmSort, dcmList, hdr, verbose, filename, nConvert);
		int isSliceTimeHHMMSS = sliceTimingSiemens2D(dcmSort, dcmList, hdr, verbose, filename, nConvert);
		sliceTimingXA(dcmSort, dcmList, hdr, verbose, filename, nConvert);
		checkSliceTiming(d0, d1, verbose, isSliceTimeHHMMSS, hdr, nConvert);
		rescueSliceTimingSiemens(d0, verbose, hdr->dim[3], filename); // desperate attempts if conventional methods fail
	}
	if (hdr->dim[3] > 1)
		sliceDir = headerDcm2Nii2(dcmList[dcmSort[0].indx], dcmList[indx1], hdr, true);
	// UNCOMMENT NEXT TWO LINES TO RE-ORDER MOSAIC WHERE CSA's protocolSliceNumber does not start with 1
	if (dcmList[dcmSort[0].indx].CSA.protocolSliceNumber1 > 1) {
		printWarning("Weird CSA 'ProtocolSliceNumber' (System/Miscellaneous/ImageNumbering reversed): VALIDATE SLICETIMING AND BVECS\n");
		// https://www.healthcare.siemens.com/siemens_hwem-hwem_ssxa_websites-context-root/wcm/idc/groups/public/@global/@imaging/@mri/documents/download/mdaz/nzmy/~edisp/mri_60_graessner-01646277.pdf
		// see https://github.com/neurolabusc/dcm2niix/issues/40
		sliceDir = -1; // not sure how to handle negative determinants?
	}
	if (sliceDir < 0) {
		// Issue 797: For Siemens MOSAICs, slice order depends on ProtocolSliceNumber not temporal order
		//  for enhanced non-mosaic images, we may need to reverse slice order as saved to disk to ensure FSL's preferred negative determinant
		//  for classic non-mosaic images, we will also isFlipZ
		if ((dcmList[dcmSort[0].indx].manufacturer == kMANUFACTURER_SIEMENS) && (dcmList[dcmSort[0].indx].CSA.mosaicSlices < 2))
			dcmList[dcmSort[0].indx].CSA.protocolSliceNumber1 = -1;
		if ((dcmList[dcmSort[0].indx].manufacturer == kMANUFACTURER_UIH) || (dcmList[dcmSort[0].indx].manufacturer == kMANUFACTURER_GE))
			dcmList[dcmSort[0].indx].CSA.protocolSliceNumber1 = -1;
	}
	sliceTimingGE(d0, filename, opts, hdr, dcmSort, dcmList);
	// ensure slice times have variability
	reverseSliceTiming(d0, verbose, hdr->dim[3]);
	bool allSame = true;
	// Issue #1015 follow-up: cap the read range at kMaxEPI3D — d0->CSA.sliceTiming
	// is a fixed kMaxEPI3D-element array; high-slice (>1024) volumes with a
	// populated sliceTiming[0] would otherwise read past the end.
	if (d0->CSA.sliceTiming[0] >= 0.0 && hdr->dim[3] <= kMaxEPI3D) {
		for (int i = 0; i < hdr->dim[3]; i++)
			if (!isSameFloatGE(d0->CSA.sliceTiming[i], d0->CSA.sliceTiming[0]))
				allSame = false;
		if (allSame)
			d0->CSA.sliceTiming[0] = -1.0;
	}
	return sliceDir;
} // sliceTiming()

void loadOverlay(char *imgname, unsigned char *img, int offset, int x, int y, int z) {
	int nvox = x * y * z;
	size_t imgszRead = (nvox + 7) >> 3; // overlay stored as 1 bit per voxel
	FILE *file = fopen(imgname, "rb");
	if (!file) {
		printError("Unable to open '%s'\n", imgname);
		return;
	}
	fseek(file, 0, SEEK_END);
	long fileLen = ftell(file);
	if (fileLen < (int)(imgszRead + offset)) {
		printWarning("File not large enough to store overlay: %s\n", imgname);
		return;
	}
	fseek(file, (long)offset, SEEK_SET);
	unsigned char *bImg = (unsigned char *)malloc(imgszRead);
	size_t sz = fread(bImg, 1, imgszRead, file);
	if (sz < imgszRead)
		printWarning("loadOverlay fread error.");
	// static unsigned char mask[] = {128, 64, 32, 16, 8, 4, 2, 1};
	static unsigned char mask[] = {1, 2, 4, 8, 16, 32, 64, 128};
	for (int i = 0; i < nvox; i++) {
		int byt = (i >> 3);
		int bit = (i % 8);
		img[i] = ((bImg[byt] & mask[bit]) != 0);
	}
	free(bImg);
	fclose(file);
	return;
} // loadOverlay()

// ---------------------------------------------------------------------------
// Siemens XA-line PhysioLogging support
// ---------------------------------------------------------------------------
// XA30/XA60 scanners (syngo MR XA*) export physio recordings as Raw Data
// Storage DICOMs containing a gzip-compressed XML payload at private tag
// (7FE1,1010). The parser flags these as d.isXAPhysio and stores the byte
// offset/length of the payload. The helpers below decompress that payload,
// extract <PhysioStream> samples and <Volume ACQUISITION_TIME_TICS> entries,
// and emit BIDS-compliant `<base>_recording-<label>_physio.tsv.gz` plus
// `_physio.json` sidecars (one pair per stream).
//
// Note: the MDH clock in XA tics is 2.5 ms; PMU recording start is operator-
// initiated, so first PMU tic typically precedes the first scan-locked
// <Volume> tic by a few seconds. BIDS StartTime carries this offset and is
// usually negative (samples before the first scan trigger).
//
// XML parsing is intentionally hand-rolled (no XML dep): the payload schema
// is fixed by Siemens and the structure is extremely regular. The DOCTYPE
// block is stripped before scanning to neutralise internal-entity payloads.

#define kMDHTicMs 2.5

// Map an XA <PhysioStream TYPE="..."> to a BIDS recording label (matches
// bidsphysio's to_physiosignal()). Returns NULL for unknown types so the
// caller can skip them.
static const char *xaPhysioBidsLabel(const char *streamType) {
	if (strcmp(streamType, "PULS") == 0)
		return "cardiac";
	if (strcmp(streamType, "RESP") == 0)
		return "respiratory";
	if (strcmp(streamType, "ECG") == 0)
		return "ecg";
	if (strcmp(streamType, "EXT") == 0)
		return "external_trigger";
	return NULL;
}

// Read a quoted attribute value from an opening XML tag (a substring that
// runs from the '<' through the matching '>'). Returns true on success.
static bool xaPhysioReadAttr(const char *tag, const char *tagEnd, const char *attr,
							 char *out, size_t outSz) {
	out[0] = '\0';
	char needle[64];
	int n = snprintf(needle, sizeof(needle), "%s=\"", attr);
	if (n <= 0 || n >= (int)sizeof(needle))
		return false;
	const char *p = strstr(tag, needle);
	if ((p == NULL) || (p >= tagEnd))
		return false;
	p += n;
	const char *q = strchr(p, '"');
	if ((q == NULL) || (q >= tagEnd))
		return false;
	size_t len = (size_t)(q - p);
	if (len >= outSz)
		len = outSz - 1;
	memcpy(out, p, len);
	out[len] = '\0';
	return true;
}

// Decompress a gzip blob from `pCmp` (length cmpSz) into a newly malloc'd
// buffer. Returns the decompressed buffer and writes its length to *unCmpOut,
// or NULL on failure. Caller frees.
//
// Note: the gzip ISIZE trailer is NOT trusted here. DICOM OB elements are
// even-length-padded, so the (7FE1,1010) value can include trailing bytes
// after the gzip stream's real end; the bytes at cmpSz-4..cmpSz-1 are then
// arbitrary, not the original ISIZE. Instead we allocate a generous output
// buffer (16x cmpSz, capped at 32 MB) and let inflate() report STREAM_END
// when it has consumed the deflate stream — total_out is the truth.
static uint8_t *xaPhysioInflate(uint8_t *pCmp, int cmpSz, uint32_t *unCmpOut) {
	*unCmpOut = 0;
	if ((cmpSz < 20) || (pCmp[0] != 0x1F) || (pCmp[1] != 0x8B) || (pCmp[2] != 0x08))
		return NULL;
	uint8_t flags = pCmp[3];
	bool isFNAME = ((flags & 0x08) == 0x08);
	bool isFCOMMENT = ((flags & 0x10) == 0x10);
	int hdrSz = 10;
	if (isFNAME) {
		for (; hdrSz < cmpSz; hdrSz++)
			if (pCmp[hdrSz] == 0)
				break;
		hdrSz++;
	}
	if (isFCOMMENT) {
		for (; hdrSz < cmpSz; hdrSz++)
			if (pCmp[hdrSz] == 0)
				break;
		hdrSz++;
	}
	if (hdrSz >= cmpSz)
		return NULL;
	// Output buffer: assume the payload won't exceed 16x compressed size,
	// capped at 32 MB to bound a hostile expansion ratio.
	size_t outCap = (size_t)cmpSz * 16;
	if (outCap > (32u * 1024u * 1024u))
		outCap = 32u * 1024u * 1024u;
	if (outCap < 65536)
		outCap = 65536;
	uint8_t *pUnCmp = (uint8_t *)malloc(outCap + 1);
	if (pUnCmp == NULL)
		return NULL;
	z_stream s;
	memset(&s, 0, sizeof(z_stream));
#ifdef myDisableMiniZ
#define MZ_DEFAULT_WINDOW_BITS 15
#endif
	if (inflateInit2(&s, -MZ_DEFAULT_WINDOW_BITS) != Z_OK) {
		free(pUnCmp);
		return NULL;
	}
	s.next_in = pCmp + hdrSz;
	s.avail_in = cmpSz - hdrSz; // include possible padding after the stream;
								// inflate() stops at STREAM_END regardless.
	s.next_out = pUnCmp;
	s.avail_out = (unsigned int)outCap;
#ifdef myDisableMiniZ
	int ret = inflate(&s, Z_FINISH);
	if ((ret != Z_STREAM_END) && (ret != Z_BUF_ERROR)) {
#else
	int ret = mz_inflate(&s, MZ_FINISH);
	if ((ret != MZ_STREAM_END) && (ret != MZ_BUF_ERROR)) {
#endif
		inflateEnd(&s);
		free(pUnCmp);
		return NULL;
	}
	// Z_BUF_ERROR is ambiguous: it fires both when the deflate stream
	// ended normally with input padding remaining (legit, the common path
	// for DICOM-padded gzip blobs) AND when the output buffer cap is hit
	// before the deflate end-marker is reached (output truncated). The
	// two are distinguishable by avail_in: if any input is left after a
	// non-STREAM_END exit, the input wasn't exhausted, which means the
	// output cap was the limiting factor. Surface that as a warning so
	// the user knows the resulting BIDS sidecar may be incomplete.
#ifdef myDisableMiniZ
	if ((ret == Z_BUF_ERROR) && (s.avail_in > 0))
#else
	if ((ret == MZ_BUF_ERROR) && (s.avail_in > 0))
#endif
		printWarning("XA PhysioLogging payload exceeded internal decompression cap; output may be truncated.\n");
	uint32_t produced = (uint32_t)s.total_out;
	inflateEnd(&s);
	if (produced == 0) {
		free(pUnCmp);
		return NULL;
	}
	pUnCmp[produced] = '\0'; // null-terminate so strstr() is safe
	*unCmpOut = produced;
	return pUnCmp;
}

// Strip every <!DOCTYPE ...> block from xmlText, modifying it in place.
// XA payloads carry a structural DTD with no entities; removing it closes
// the billion-laughs / internal-entity surface (matches the bidsphysio
// Python parser). Each DOCTYPE is overwritten with spaces to preserve
// byte offsets (cheap and avoids reallocation).
static void xaPhysioStripDoctype(char *xmlText) {
	for (;;) {
		char *p = strstr(xmlText, "<!DOCTYPE");
		if (p == NULL)
			return;
		// Look for an internal subset; if absent, end at the first '>'.
		char *bracket = strchr(p, '[');
		char *gt = strchr(p, '>');
		char *end;
		if ((bracket != NULL) && ((gt == NULL) || (bracket < gt))) {
			char *closeBracket = strstr(bracket, "]");
			if (closeBracket == NULL)
				return;
			end = strchr(closeBracket, '>');
			if (end == NULL)
				return;
		} else {
			end = gt;
			if (end == NULL)
				return;
		}
		for (char *q = p; q <= end; q++)
			*q = ' ';
	}
}

// Stable-sort (ticArr, signal) jointly by tic in ascending order. Document
// order matches scanner emission order in known Siemens output, but a
// malformed payload with reordered samples would otherwise yield non-
// monotonic timestamps, breaking the span/(N-1) sample-rate calc and the
// trigger rasteriser's monotonicity assumption. Bubble sort is adequate:
// it short-circuits to O(n) on already-sorted input (the typical case),
// and even O(n^2) is one-shot per series. Used by both XA and CMRR paths.
static void physioBidsSortByTic(long *ticArr, double *signal, int n) {
	bool swapped = true;
	while (swapped) {
		swapped = false;
		for (int i = 1; i < n; i++) {
			if (ticArr[i - 1] > ticArr[i]) {
				long tt = ticArr[i - 1];
				ticArr[i - 1] = ticArr[i];
				ticArr[i] = tt;
				double ts = signal[i - 1];
				signal[i - 1] = signal[i];
				signal[i] = ts;
				swapped = true;
			}
		}
	}
}

// Rebuild a sparsely-sampled physio stream on the uniform timeline implied
// by its sampling rate. Returns malloc'd `outSignal` (length *outN) with
// missing samples set to NaN, and `outTrigger` (length *outN) with 1s at
// the indices nearest each volume tic that falls inside the recording
// window. This matches the bidsphysio Python parser's plug_missing_data
// step so consumers see uniform-rate BIDS output regardless of whether
// the source PMU was regular (PULS, RESP) or sparse (EXT pulses).
//
// Inputs: ticArr / signal of length n in MDH tics, dtMs sample period in
// ms, volTics / volN volume timeline. Output expected sample count is
// round(duration_ms / dtMs) + 1 (fencepost), matching bidsphysio.
// Rasterise a sparse trigger-tic array onto an existing uniform grid.
// firstTic = origin (ticArr[0] of the carrying stream), lastTic = end
// (ticArr[n-1]), dtTics = sample period in tics, expN = grid length.
// Returns a calloc'd uint8_t array of length expN with 1 at each matching
// sample (ceil-snap, "first sample whose time is >= trigger") or NULL on
// allocation failure / empty input. Triggers outside [firstTic, lastTic]
// are dropped to match bidsphysio's behaviour. Shared by the scanner
// volume trigger pass and any per-stream physio-event trigger pass.
static uint8_t *physioBidsRasterTrigger(long firstTic, long lastTic, double dtTics,
										int expN, const long *tics, int n) {
	if ((tics == NULL) || (n <= 0) || (expN <= 0) || (dtTics <= 0.0))
		return NULL;
	uint8_t *u = (uint8_t *)calloc((size_t)expN, sizeof(uint8_t));
	if (u == NULL)
		return NULL;
	for (int i = 0; i < n; i++) {
		long t = tics[i];
		if ((t < firstTic) || (t > lastTic))
			continue;
		double off = (double)(t - firstTic) / dtTics;
		int idx = (int)ceil(off);
		if (idx < 0)
			idx = 0;
		if (idx >= expN)
			idx = expN - 1;
		u[idx] = 1;
	}
	return u;
}

static void physioBidsFillUniform(const long *ticArr, const double *signal, int n,
								  double dtMs,
								  const long *volTics, int volN,
								  const long *peakTics, int peakN,
								  double **outSignal,
								  uint8_t **outTrigger,
								  uint8_t **outPeakTrigger,
								  int *outN,
								  bool *outOom) {
	*outSignal = NULL;
	*outTrigger = NULL;
	if (outPeakTrigger != NULL)
		*outPeakTrigger = NULL;
	*outN = 0;
	// outOom distinguishes an allocation failure (caller must fail the
	// stream, not roll it into "no sensors connected") from degenerate
	// input (n<2 / non-positive dt — legitimately skippable). M1/M2 fixed
	// the writer + peak-raster OOM paths; this closes the signal-buffer and
	// scanner-trigger-raster OOM paths the same way.
	if (outOom != NULL)
		*outOom = false;
	// Reject non-finite dt as well as non-positive: CMRR SampleTime is parsed
	// with atof (~:10711), so a malformed "inf"/"nan" token yields dtMs = inf/nan.
	// inf passes a bare `> 0` test and nan passes a bare `<= 0` test, so without
	// the isfinite() gate dtTics would be inf/nan, expD would collapse to 1.0
	// (passing the span guard below), and every sample would map to index ~0 —
	// a corrupt-but-"successful" TSV. Fail closed instead (degenerate skip).
	if ((n < 2) || (dtMs <= 0.0) || (!isfinite(dtMs)))
		return;
	// Sample period expressed in tics so we can index without losing
	// precision on the 2.5 ms tic boundaries.
	double dtTics = dtMs / kMDHTicMs;
	if (dtTics <= 0.0)
		return;
	double spanTics = (double)(ticArr[n - 1] - ticArr[0]);
	// Bound the raster length in the double domain BEFORE the int cast. ticArr
	// tics are strtol-parsed with only a >=0 floor (XA/CMRR), so a corrupt or
	// hostile timestamp can make spanTics/dtTics exceed INT_MAX — the (int) cast
	// would then be undefined behaviour, and a wrap to a small positive value
	// would under-allocate uS and silently funnel many samples into the last
	// bucket (idx clamps below). Reject the implausible span fail-closed (same
	// contract as the alloc-OOM path) rather than rasterising corrupt data.
	double expD = floor(spanTics / dtTics + 0.5) + 1.0;
	if ((!isfinite(expD)) || (expD < 1.0) || (expD > (double)(INT_MAX - 2))) {
		printWarning("Physio: implausible time span (%g tics / %g) — discarding stream\n", spanTics, dtTics);
		if (outOom != NULL)
			*outOom = true;
		return;
	}
	int expN = (int)expD;
	if (expN < n)
		expN = n; // never lose a real sample to rounding
	double *uS = (double *)malloc(sizeof(double) * (size_t)expN);
	if (uS == NULL) {
		if (outOom != NULL)
			*outOom = true;
		return;
	}
	for (int i = 0; i < expN; i++)
		uS[i] = NAN;
	long firstTic = ticArr[0];
	for (int i = 0; i < n; i++) {
		double off = (double)(ticArr[i] - firstTic) / dtTics;
		int idx = (int)floor(off + 0.5);
		if (idx < 0)
			idx = 0;
		if (idx >= expN)
			idx = expN - 1;
		uS[idx] = signal[i];
	}
	long lastTic = ticArr[n - 1];
	// Allocate the scanner-trigger raster only when there are scanner tics
	// to write. The caller (physioBidsEmitStream) already gates the writer's
	// column 2 on `volN > 0`, so an empty raster is never emitted. Skipping
	// the alloc when volN == 0 keeps the signal+peak schema (no scanner
	// triggers but firmware peaks present) from being silently dropped on
	// an unused calloc OOM.
	uint8_t *uT = NULL;
	if (volN > 0) {
		uT = physioBidsRasterTrigger(firstTic, lastTic, dtTics, expN, volTics, volN);
		if (uT == NULL) {
			// physioBidsRasterTrigger returned NULL despite volN > 0 — calloc
			// failed. The writer hard-requires a non-NULL pointer for column 2
			// when scanner triggers were requested, so the entire stream
			// cannot be emitted. Bail with the signal buffer cleaned up.
			if (outOom != NULL)
				*outOom = true;
			free(uS);
			return;
		}
	}
	uint8_t *uP = NULL;
	if ((outPeakTrigger != NULL) && (peakN > 0)) {
		uP = physioBidsRasterTrigger(firstTic, lastTic, dtTics, expN, peakTics, peakN);
		// Warn-once if the peak column was promised (peakN>0) but the
		// rasteriser returned NULL (calloc OOM). Caller will see uP=NULL
		// and return kPhysioEmitFailed (M2) — the stream is failed rather
		// than silently degraded to 2 columns. Rare, but worth surfacing.
		if (uP == NULL)
			printWarning("CMRR PMU: physio-event trigger column dropped (allocation failure for %d-sample raster)\n", expN);
	}
	*outSignal = uS;
	*outTrigger = uT;
	if (outPeakTrigger != NULL)
		*outPeakTrigger = uP;
	*outN = expN;
}

// Forward declaration so physioBidsEmitStream below can call it; the
// definition follows immediately after. Returns true when both the JSON
// sidecar and the gzipped TSV were written successfully; false on any
// allocation, fopen, fwrite-short, or deflate failure (audit 2026-06-11
// M1). On false return, the caller MUST treat the stream as failed
// rather than partially-written; the writer best-effort unlinks any
// partial files before returning.
static bool xaPhysioWriteStreamFiles(const char *baseName, const char *label,
									 const double *signal, const uint8_t *trigger,
									 const char *peakLabel, const uint8_t *peakTrigger,
									 int nSamples, double sampFreq,
									 double startTimeSec, int gzLevel, const char *cmrrMeasurementUuid);

// One-shot emit of a single physio stream as a BIDS sidecar pair, given
// per-stream sample arrays and the volume timeline. Encapsulates the steps
// shared by both the XA and CMRR converters: rebuild on a uniform timeline
// (with NaN-fill for sparse streams), compute the BIDS StartTime by
// truncating to integer milliseconds (matching bidsphysio's `int(t_start_ms)
// / 1000`), and call xaPhysioWriteStreamFiles. Returns a tri-state
// PhysioEmitStatus: kPhysioEmitOk when a stream was emitted, kPhysioEmitSkipped
// for a degenerate/empty input (not an error), and kPhysioEmitFailed on an
// allocation or write failure (caller must treat as a conversion failure).
// See the Return semantics note on the enum below for the canonical detail.
//
// `peakTics`/`peakN` + `peakLabel` are optional: when non-NULL/positive
// they emit a 3rd column carrying the physiological-event triggers
// (`PULS_TRIGGER` / `RESP_TRIGGER` from the CMRR PMU log) at the nearest
// BIDS sample, with `peakLabel` as the JSON `Columns` entry (e.g.
// `cardiac_trigger`, `respiratory_trigger`). The standalone BIDS-canonical
// `trigger` column keeps its scanner-volume-only semantics — this matches
// the BIDS spec's "continuous measurement of the scanner trigger signal"
// description and stays byte-compatible with bidsphysio for that column.
//
// Caller retains ownership of ticArr/signal/volTics/peakTics; this
// function only allocates and frees the uniform-grid working buffers
// internally.
//
// Return semantics (audit 2026-06-11 M1+M2): three-state, distinguishing
//   kPhysioEmitOk      — file pair written to disk.
//   kPhysioEmitSkipped — nothing emit-able from the input (degenerate
//                        timeline / empty grid); not an error.
//   kPhysioEmitFailed  — tried but hit an allocation / write failure
//                        (raster OOM, JSON alloc, fopen, fwrite-short,
//                        deflate, etc.). Caller MUST treat this as a
//                        conversion failure rather than rolling it into
//                        "no sensors connected".
typedef enum {
	kPhysioEmitOk = 0,
	kPhysioEmitSkipped,
	kPhysioEmitFailed,
} PhysioEmitStatus;

static PhysioEmitStatus physioBidsEmitStream(const char *baseName, const char *label,
											 const long *ticArr, const double *signal, int n,
											 double dtMs, double sampFreq,
											 const long *volTics, int volN,
											 const long *peakTics, int peakN,
											 const char *peakLabel,
											 int gzLevel, const char *cmrrMeasurementUuid) {
	double *uSignal = NULL;
	uint8_t *uTrig = NULL;
	uint8_t *uPeak = NULL;
	int uN = 0;
	bool fillOom = false;
	physioBidsFillUniform(ticArr, signal, n, dtMs,
						  volTics, volN,
						  peakTics, peakN,
						  &uSignal, &uTrig, &uPeak, &uN, &fillOom);
	if ((uSignal == NULL) || (uN < 1)) {
		free(uSignal);
		free(uTrig);
		free(uPeak);
		// An allocation failure (signal buffer or scanner-trigger raster) must
		// surface as a conversion failure; only genuinely degenerate input
		// (n<2 / non-positive dt) is a benign skip. Pre-M2 both collapsed to
		// Skipped → "no sensors connected" → EXIT_SUCCESS under memory pressure.
		return fillOom ? kPhysioEmitFailed : kPhysioEmitSkipped;
	}
	// M2: a requested peak column that came back NULL means the raster
	// allocator failed. The writer would silently emit a 2-column TSV when
	// the JSON Columns list (built from `peakLabel` separately downstream)
	// still claimed 3 — schema drift under memory pressure. Treat as
	// stream failure so the caller can report it instead of pretending
	// success. (physioBidsFillUniform already warned about the OOM.)
	if ((peakN > 0) && (uPeak == NULL)) {
		free(uSignal);
		free(uTrig);
		return kPhysioEmitFailed;
	}
	// StartTime per BIDS: physio-timeline t=0 expressed relative to the
	// first scan trigger. Negative means PMU recording started before
	// the first acquired volume (the typical manual head-start).
	// Truncate to integer ms in the integer-tic domain to match bidsphysio
	// while avoiding the floating-point precision loss bidsphysio incurs
	// from its tics → seconds → milliseconds → int chain.
	double startTimeSec;
	if (volN > 0) {
		double startTimeMs = (double)(ticArr[0] - volTics[0]) * kMDHTicMs;
		startTimeSec = (double)((long)startTimeMs) / 1000.0;
	} else
		startTimeSec = 0.0;
	bool wroteOk = xaPhysioWriteStreamFiles(baseName, label, uSignal,
											(volN > 0) ? uTrig : NULL,
											(uPeak != NULL) ? peakLabel : NULL, uPeak,
											uN, sampFreq, startTimeSec, gzLevel, cmrrMeasurementUuid);
	free(uSignal);
	free(uTrig);
	free(uPeak);
	return wroteOk ? kPhysioEmitOk : kPhysioEmitFailed;
}

// True if any <stem>_recording-<label>_physio file exists: the labels depend on the recording.
static bool physioExists(const char *stem) {
	char dirPath[PATH_MAX] = ".";
	const char *name = strrchr(stem, kPathSeparator);
	if (name != NULL) {
		snprintf(dirPath, sizeof(dirPath), "%.*s", (int)(name - stem), stem);
		name++;
	} else
		name = stem;
	tinydir_dir dir;
	if (tinydir_open(&dir, dirPath) != 0)
		return false;
	size_t n = strlen(name);
	bool hit = false;
	while (dir.has_next && !hit) {
		tinydir_file file;
		if (tinydir_readfile(&dir, &file) == 0)
			hit = (strncmp(file.name, name, n) == 0) && (strncmp(file.name + n, "_recording-", 11) == 0) && (strstr(file.name + n, "_physio.") != NULL);
		tinydir_next(&dir);
	}
	tinydir_close(&dir);
	return hit;
}

// Write `<base>_recording-<label>_physio.tsv.gz` (gzipped, no header row,
// per BIDS convention) plus the matching JSON sidecar with Columns,
// SamplingFrequency, and StartTime. NaN signal values are emitted as
// the literal string `n/a` per the bids-validator's TSV missing-value
// convention.
//
// Two optional columns:
//   * `trigger`  — scanner volume triggers (BIDS-canonical column).
//   * `<peakLabel>` — per-stream physiological-event triggers (e.g.
//     `cardiac_trigger` from `PULS_TRIGGER`, `respiratory_trigger`
//     from `RESP_TRIGGER`). Out-of-band marker that the firmware
//     detected a heartbeat / breath at this sample. Independent of
//     the scanner column so consumers can pick what they need.
static bool xaPhysioWriteStreamFiles(const char *baseName, const char *label,
									 const double *signal, const uint8_t *trigger,
									 const char *peakLabel, const uint8_t *peakTrigger,
									 int nSamples, double sampFreq,
									 double startTimeSec, int gzLevel, const char *cmrrMeasurementUuid) {
	char outBase[PATH_MAX];
	snprintf(outBase, sizeof(outBase), "%s_recording-%s_physio", baseName, label);
	char jsonPath[PATH_MAX];
	snprintf(jsonPath, sizeof(jsonPath), "%s.json", outBase);
	char tsvPath[PATH_MAX];
	snprintf(tsvPath, sizeof(tsvPath), "%s.tsv.gz", outBase);
	// JSON sidecar via cJSON. Audit 2026-06-11 M1: every allocator can return
	// NULL under memory pressure; previously these were unchecked and the
	// writer happily passed NULLs into cJSON_AddItemToObject (UB) or fwrote
	// a NULL jsonStr. On any failure we now bail with the partial outputs
	// unlinked so a follow-up retry doesn't see a half-written file.
	cJSON *root = cJSON_CreateObject();
	cJSON *cols = cJSON_CreateArray();
	cJSON *sigName = cJSON_CreateString(label);
	cJSON *trigName = (trigger != NULL) ? cJSON_CreateString("trigger") : NULL;
	cJSON *peakName = ((peakTrigger != NULL) && (peakLabel != NULL) && (peakLabel[0] != '\0'))
						  ? cJSON_CreateString(peakLabel)
						  : NULL;
	// PhysioType is RECOMMENDED by BIDS (default "generic", which MUST be
	// assumed when absent). The scanner cardiac/respiratory/trigger streams we
	// emit follow the column-naming recommendations for "generic" recordings
	// (the only other allowed keyword is "eyetrack"), so "generic" is correct
	// and silences the validator's SIDECAR_KEY_RECOMMENDED(PhysioType) warning.
	cJSON *physioType = cJSON_CreateString("generic");
	cJSON *sampHz = cJSON_CreateNumber(sampFreq);
	cJSON *startT = cJSON_CreateNumber(startTimeSec);
	if (root == NULL || cols == NULL || sigName == NULL || physioType == NULL || sampHz == NULL || startT == NULL ||
		(trigger != NULL && trigName == NULL) || (peakName == NULL && peakTrigger != NULL &&
												  peakLabel != NULL && peakLabel[0] != '\0')) {
		cJSON_Delete(root);
		cJSON_Delete(cols);
		cJSON_Delete(sigName);
		cJSON_Delete(trigName);
		cJSON_Delete(peakName);
		cJSON_Delete(physioType);
		cJSON_Delete(sampHz);
		cJSON_Delete(startT);
		printWarning("Physio: JSON allocation failed for %s — skipping stream\n", label);
		return false;
	}
	cJSON_AddItemToArray(cols, sigName);
	if (trigName != NULL)
		cJSON_AddItemToArray(cols, trigName);
	if (peakName != NULL)
		cJSON_AddItemToArray(cols, peakName);
	cJSON_AddItemToObject(root, "PhysioType", physioType);
	cJSON_AddItemToObject(root, "Columns", cols);
	cJSON_AddItemToObject(root, "SamplingFrequency", sampHz);
	cJSON_AddItemToObject(root, "StartTime", startT);
	if (cmrrMeasurementUuid != NULL)
		cJSON_AddStringToObject(root, kCMRRMeasurementUuidJsonKey, cmrrMeasurementUuid);
	// An attach can fail (key strdup OOM), silently dropping a BIDS-required key;
	// verify every attach landed and fail closed (physio contract). The dropped
	// item leaks on this already-failing OOM path.
	int expectCols = 1 + ((trigName != NULL) ? 1 : 0) + ((peakName != NULL) ? 1 : 0);
	if ((cJSON_GetArraySize(cols) != expectCols) ||
		(cJSON_GetObjectItem(root, "PhysioType") == NULL) ||
		(cJSON_GetObjectItem(root, "Columns") == NULL) ||
		(cJSON_GetObjectItem(root, "SamplingFrequency") == NULL) ||
		(cJSON_GetObjectItem(root, "StartTime") == NULL) ||
		((cmrrMeasurementUuid != NULL) && (cJSON_GetObjectItem(root, kCMRRMeasurementUuidJsonKey) == NULL))) {
		cJSON_Delete(root);
		printWarning("Physio: JSON key attachment failed for %s — discarding stream\n", label);
		return false;
	}
	// Document the non-standard firmware-peak column so the validator does not
	// warn TSV_ADDITIONAL_COLUMNS_UNDEFINED. `cardiac`/`respiratory`/`trigger`
	// are BIDS-recognized generic-physio column names (no description needed);
	// the per-stream peak column (peakLabel, e.g. `cardiac_trigger`) is a
	// dcm2niix-specific deviation and MUST carry a column-description object.
	// Best-effort RECOMMENDED metadata: a strdup OOM here degrades to the prior
	// validator warning rather than a corrupt sidecar, so it stays outside the
	// fail-closed required-key check above.
	if (peakName != NULL) {
		cJSON *peakDesc = cJSON_CreateObject();
		if (peakDesc != NULL) {
			cJSON_AddStringToObject(peakDesc, "Description",
									"Firmware-detected physiological event peak (e.g. cardiac R-wave or respiratory peak): 1 at a sample the scanner flagged as a detected peak, 0 otherwise. Independent of the scanner-volume `trigger` column.");
			cJSON_AddItemToObject(root, peakLabel, peakDesc);
		}
	}
	char *jsonStr = cJSON_Print(root);
	cJSON_Delete(root);
	if (jsonStr == NULL) {
		printWarning("Physio: JSON serialization failed for %s — skipping stream\n", label);
		return false;
	}
	FILE *fJson = fopen(jsonPath, "wb");
	if (fJson == NULL) {
		printWarning("Physio: could not open %s for writing — skipping stream\n", jsonPath);
		free(jsonStr);
		return false;
	}
	size_t jsonLen = strlen(jsonStr);
	bool jsonOk = (fwrite(jsonStr, 1, jsonLen, fJson) == jsonLen) && (fputc('\n', fJson) != EOF);
	if (fclose(fJson) != 0)
		jsonOk = false;
	free(jsonStr);
	if (!jsonOk) {
		printWarning("Physio: short write on %s — discarding partial output\n", jsonPath);
		unlink(jsonPath);
		return false;
	}
	// TSV: build the uncompressed body, then gzip it (mirrors writeNiiGz).
	// Worst case per sample: signal up to ~24 chars + tab + "1" + newline.
	size_t bufCap = (size_t)nSamples * 32 + 16;
	char *tsv = (char *)malloc(bufCap);
	if (tsv == NULL) {
		printWarning("Physio: TSV buffer alloc failed for %s — discarding partial output\n", label);
		unlink(jsonPath);
		return false;
	}
	size_t tsvLen = 0;
	int i;
	for (i = 0; i < nSamples; i++) {
		int n;
		// NaN values come from physioBidsFillUniform when a uniform-rate
		// timeline is reconstructed from sparsely-sampled input (e.g. EXT
		// trigger pulses) or when the source PMU stream had sample dropouts.
		// Emit BIDS-canonical "n/a" — the bids-validator rejects "nan"/"NaN"/
		// "NA"/"na" with TSV_VALUE_INCORRECT_TYPE and an explicit "did you
		// mean 'n/a'?" hint (bids-core/src/tables.rs nan_hint_regex). Earlier
		// versions emitted the literal "nan" to byte-match bidsphysio /
		// pandas; that compatibility goal is retired in favour of validator
		// compliance.
		// Build the row column-by-column: each optional column emits only
		// when its source pointer is non-NULL. This makes the four schemas
		// (signal / signal+trigger / signal+peak / signal+trigger+peak)
		// fall out of the same code path. A previous version gated the peak
		// emission inside the `trigger != NULL` branch — emitting the JSON
		// peak column but no TSV value when ACQUISITION_INFO was absent
		// (silent data loss).
		// Emit BIDS "n/a" for any non-finite value, not just NaN: a hostile/
		// malformed CMRR sample token ("inf") parsed by strtod (~:10785) would
		// otherwise print the literal "inf" — invalid TSV. isfinite() folds
		// inf/-inf into the same n/a path as NaN (valid data is always finite).
		bool isNan = !isfinite(signal[i]);
		char *q = tsv + tsvLen;
		size_t rem = bufCap - tsvLen;
		n = isNan ? snprintf(q, rem, "n/a") : snprintf(q, rem, "%.4f", signal[i]);
		if (n < 0 || (size_t)n >= rem)
			break;
		size_t used = (size_t)n;
		if (trigger != NULL) {
			n = snprintf(q + used, rem - used, "\t%d", (int)trigger[i]);
			if (n < 0 || (size_t)n >= rem - used)
				break;
			used += (size_t)n;
		}
		if (peakTrigger != NULL) {
			n = snprintf(q + used, rem - used, "\t%d", (int)peakTrigger[i]);
			if (n < 0 || (size_t)n >= rem - used)
				break;
			used += (size_t)n;
		}
		n = snprintf(q + used, rem - used, "\n");
		if (n < 0 || (size_t)n >= rem - used)
			break;
		tsvLen += used + (size_t)n;
	}
	// Fail closed if any row could not be serialized (snprintf overflow on a
	// hostile/oversized value broke the loop early). The bufCap budget of 32
	// bytes/sample is the in-range worst case; an out-of-range double printed
	// with %.4f can exceed it. Emitting a silently-truncated TSV with success
	// status would lose physio samples without surfacing the failure — same
	// fail-closed contract as the JSON/deflate paths above (M1/M2 cycle).
	if (i != nSamples) {
		printWarning("Physio: TSV row %d of %d overflowed buffer for %s — discarding partial output\n", i, nSamples, label);
		free(tsv);
		unlink(jsonPath);
		return false;
	}
	// Gzip-compress tsv body. Same single-shot deflate-then-write pattern as
	// writeNiiGz: raw deflate output, then prepend a 10-byte gzip header and
	// append CRC32 + ISIZE.
	unsigned long cmpCap = mz_compressBound((unsigned long)tsvLen);
	unsigned char *pCmp = (unsigned char *)malloc(cmpCap);
	if (pCmp == NULL) {
		printWarning("Physio: gzip buffer alloc failed for %s — discarding partial output\n", label);
		free(tsv);
		unlink(jsonPath);
		return false;
	}
	z_stream strm;
	memset(&strm, 0, sizeof(z_stream));
	strm.next_out = pCmp;
	strm.avail_out = (unsigned int)cmpCap;
	int zLevel = MZ_DEFAULT_LEVEL;
	if ((gzLevel > 0) && (gzLevel < 11))
		zLevel = gzLevel;
	if (zLevel > MZ_UBER_COMPRESSION)
		zLevel = MZ_UBER_COMPRESSION;
	if (deflateInit(&strm, zLevel) != Z_OK) {
		printWarning("Physio: deflateInit failed for %s — discarding partial output\n", label);
		free(pCmp);
		free(tsv);
		unlink(jsonPath);
		return false;
	}
	strm.next_in = (uint8_t *)tsv;
	strm.avail_in = (unsigned int)tsvLen;
	int defStatus = deflate(&strm, Z_FINISH);
	deflateEnd(&strm);
	if (defStatus != Z_STREAM_END) {
		printWarning("Physio: deflate did not finish stream for %s — discarding partial output\n", label);
		free(pCmp);
		free(tsv);
		unlink(jsonPath);
		return false;
	}
	unsigned long crc = mz_crc32(0L, Z_NULL, 0);
	crc = mz_crc32(crc, (unsigned char *)tsv, (unsigned int)tsvLen);
	unsigned long cmpLen = strm.total_out;
	FILE *fGz = fopen(tsvPath, "wb");
	if (fGz == NULL) {
		printWarning("Physio: could not open %s for writing — discarding partial output\n", tsvPath);
		free(pCmp);
		free(tsv);
		unlink(jsonPath);
		return false;
	}
	bool tsvOk = true;
	tsvOk = tsvOk && (fputc(0x1F, fGz) != EOF);
	tsvOk = tsvOk && (fputc((unsigned char)0x8B, fGz) != EOF);
	tsvOk = tsvOk && (fputc(0x08, fGz) != EOF);
	tsvOk = tsvOk && (fputc(0x00, fGz) != EOF);
	tsvOk = tsvOk && (fputc(0x00, fGz) != EOF); // mtime
	tsvOk = tsvOk && (fputc(0x00, fGz) != EOF);
	tsvOk = tsvOk && (fputc(0x00, fGz) != EOF);
	tsvOk = tsvOk && (fputc(0x00, fGz) != EOF);
	tsvOk = tsvOk && (fputc(0x00, fGz) != EOF); // xfl
	tsvOk = tsvOk && (fputc((unsigned char)0xFF, fGz) != EOF); // os = unknown
	// Skip 2-byte zlib header at pCmp[0..1] and 4-byte adler at the tail.
	if (cmpLen >= 6) {
		size_t deflBytes = (size_t)cmpLen - 6;
		tsvOk = tsvOk && (fwrite(&pCmp[2], 1, deflBytes, fGz) == deflBytes);
	}
	tsvOk = tsvOk && (fputc((unsigned char)(crc), fGz) != EOF);
	tsvOk = tsvOk && (fputc((unsigned char)(crc >> 8), fGz) != EOF);
	tsvOk = tsvOk && (fputc((unsigned char)(crc >> 16), fGz) != EOF);
	tsvOk = tsvOk && (fputc((unsigned char)(crc >> 24), fGz) != EOF);
	tsvOk = tsvOk && (fputc((unsigned char)(strm.total_in), fGz) != EOF);
	tsvOk = tsvOk && (fputc((unsigned char)(strm.total_in >> 8), fGz) != EOF);
	tsvOk = tsvOk && (fputc((unsigned char)(strm.total_in >> 16), fGz) != EOF);
	tsvOk = tsvOk && (fputc((unsigned char)(strm.total_in >> 24), fGz) != EOF);
	if (fclose(fGz) != 0)
		tsvOk = false;
	free(pCmp);
	free(tsv);
	if (!tsvOk) {
		printWarning("Physio: short write on %s — discarding partial output\n", tsvPath);
		unlink(jsonPath);
		unlink(tsvPath);
		return false;
	}
	printMessage("Wrote %s and %s\n", tsvPath, jsonPath);
	return true;
}

// Top-level: read the gzip-XML payload from infname, parse out streams and
// volume tics, and write a BIDS sidecar pair per stream. Returns
// EXIT_FAILURE only on read/parse errors that block the run; an empty
// payload (no streams matched, or all rejected by physioBidsEmitStream)
// returns EXIT_SUCCESS with a printWarning so a missing-sensors series
// does not flip the outer "all done" report to kEXIT_SOME_OK_SOME_BAD.
static int xaPhysioConvert(struct TDICOMdata d, const char *infname,
						   const char *baseName, struct TDCMopts opts) {
	if ((d.xaPhysioOffset <= 0) || (d.xaPhysioBytes < 20))
		return EXIT_FAILURE;
	FILE *f = fopen(infname, "rb");
	if (f == NULL)
		return EXIT_FAILURE;
	fseek(f, d.xaPhysioOffset, SEEK_SET);
	uint8_t *pCmp = (uint8_t *)malloc(d.xaPhysioBytes);
	if (pCmp == NULL) {
		fclose(f);
		return EXIT_FAILURE;
	}
	if ((int)fread(pCmp, 1, d.xaPhysioBytes, f) != d.xaPhysioBytes) {
		free(pCmp);
		fclose(f);
		return EXIT_FAILURE;
	}
	fclose(f);
	uint32_t xmlLen = 0;
	uint8_t *xmlBytes = xaPhysioInflate(pCmp, d.xaPhysioBytes, &xmlLen);
	free(pCmp);
	if (xmlBytes == NULL) {
		printWarning("XA PhysioLogging payload could not be decompressed.\n");
		return EXIT_FAILURE;
	}
	char *xml = (char *)xmlBytes;
	xaPhysioStripDoctype(xml);
	// Collect Volume ACQUISITION_TIME_TICS from <VolumeAcquisitionDescription>.
	// These are scan-locked timestamps (one per acquired volume) and are used
	// both as triggers and to compute the StartTime offset relative to the
	// PMU stream (which starts manually, before the scan).
	int volCap = 64, volN = 0;
	long *volTics = (long *)malloc(sizeof(long) * volCap);
	if (volTics == NULL) {
		free(xmlBytes);
		return EXIT_FAILURE;
	}
	const char *vp = xml;
	while ((vp = strstr(vp, "<Volume ")) != NULL) {
		const char *vEnd = strchr(vp, '>');
		if (vEnd == NULL)
			break;
		char buf[64];
		if (xaPhysioReadAttr(vp, vEnd, "ACQUISITION_TIME_TICS", buf, sizeof(buf))) {
			// strtol+endp (not atol): a malformed XA volume tic would collapse
			// to 0, fabricating a scanner trigger at tic 0 AND poisoning
			// volTics[0] — the StartTime anchor (ticArr[0] - volTics[0]).
			// Mirrors the CMRR ACQ_START parse; consumed-the-start check only
			// (not full-token) so a trailing-space XML attr value is tolerated.
			// Malformed → skip the volume, do not grow or store.
			char *endpV;
			long vt = strtol(buf, &endpV, 10);
			if ((endpV != buf) && (vt >= 0)) {
				if (volN >= volCap) {
					volCap *= 2;
					long *tmp = (long *)realloc(volTics, sizeof(long) * volCap);
					if (tmp == NULL) {
						free(volTics);
						free(xmlBytes);
						return EXIT_FAILURE;
					}
					volTics = tmp;
				}
				volTics[volN++] = vt;
			}
		}
		vp = vEnd + 1;
	}
	int wrote = 0;
	int writeFails = 0; // M1: tally attempts that hit a write/alloc failure
	// Iterate <PhysioStream TYPE="X">...</PhysioStream> blocks.
	const char *sp = xml;
	while ((sp = strstr(sp, "<PhysioStream ")) != NULL) {
		const char *sTagEnd = strchr(sp, '>');
		if (sTagEnd == NULL)
			break;
		char streamType[32];
		if (!xaPhysioReadAttr(sp, sTagEnd, "TYPE", streamType, sizeof(streamType))) {
			sp = sTagEnd + 1;
			continue;
		}
		const char *sClose = strstr(sTagEnd, "</PhysioStream>");
		if (sClose == NULL)
			break;
		const char *label = xaPhysioBidsLabel(streamType);
		if (label == NULL) {
			if (opts.isVerbose)
				printMessage("Skipping unknown XA PhysioStream TYPE='%s'\n", streamType);
			sp = sClose + 1;
			continue;
		}
		// Pre-count <PMU> elements within this stream.
		int nCap = 0;
		const char *cp = sTagEnd;
		while ((cp = strstr(cp, "<PMU ")) != NULL) {
			if (cp >= sClose)
				break;
			nCap++;
			cp += 5;
		}
		if (nCap < 2) {
			if (opts.isVerbose)
				printMessage("Skipping XA stream %s: only %d sample(s)\n", streamType, nCap);
			sp = sClose + 1;
			continue;
		}
		double *signal = (double *)malloc(sizeof(double) * nCap);
		long *ticArr = (long *)malloc(sizeof(long) * nCap);
		if ((signal == NULL) || (ticArr == NULL)) {
			free(signal);
			free(ticArr);
			sp = sClose + 1;
			continue;
		}
		int n = 0;
		const char *pp = sTagEnd;
		while (((pp = strstr(pp, "<PMU ")) != NULL) && (pp < sClose) && (n < nCap)) {
			const char *pEnd = strchr(pp, '>');
			if ((pEnd == NULL) || (pEnd > sClose))
				break;
			char ticBuf[32], dataBuf[32];
			if (xaPhysioReadAttr(pp, pEnd, "TIME_TICS", ticBuf, sizeof(ticBuf)) &&
				xaPhysioReadAttr(pp, pEnd, "DATA", dataBuf, sizeof(dataBuf))) {
				char *endp;
				long tic = strtol(ticBuf, &endp, 10);
				if ((endp != ticBuf) && (tic >= 0)) {
					double v = strtod(dataBuf, &endp);
					if (endp != dataBuf) {
						ticArr[n] = tic;
						signal[n] = v;
						n++;
					}
				}
			}
			pp = pEnd + 1;
		}
		if (n < 2) {
			free(signal);
			free(ticArr);
			sp = sClose + 1;
			continue;
		}
		physioBidsSortByTic(ticArr, signal, n);
		// As-acquired sample interval: span / (N-1) ms (fencepost). After
		// sorting, ticArr[n-1] >= ticArr[0]; if they are equal (all samples
		// share one timestamp) the recording is malformed and producing a
		// SamplingFrequency of 0 in the JSON sidecar would be invalid BIDS,
		// so skip the stream with a warning.
		double dtMs = ((double)(ticArr[n - 1] - ticArr[0]) * kMDHTicMs) / (double)(n - 1);
		if (dtMs <= 0.0) {
			printWarning("XA stream %s has non-positive sample interval; skipping.\n", streamType);
			free(signal);
			free(ticArr);
			sp = sClose + 1;
			continue;
		}
		double sampFreq = 1000.0 / dtMs;
		// XA-line PhysioLogging gzip-XML has no per-row PULS_TRIGGER /
		// RESP_TRIGGER markers (the <PhysioTriggers> XML element carries
		// those, in a separate parser path that isn't wired in here yet).
		// Pass NULL for the peak channel so we emit a 2-column TSV.
		PhysioEmitStatus st = physioBidsEmitStream(baseName, label, ticArr, signal, n, dtMs,
												   sampFreq, volTics, volN,
												   NULL, 0, NULL, opts.gzLevel, NULL);
		if (st == kPhysioEmitOk)
			wrote++;
		else if (st == kPhysioEmitFailed)
			writeFails++;
		free(signal);
		free(ticArr);
		sp = sClose + 1;
	}
	free(volTics);
	free(xmlBytes);
	if (writeFails > 0) {
		// Audit 2026-06-11 M1: any stream attempted but failed to write
		// (raster OOM, JSON alloc, fopen, short fwrite, deflate) propagates
		// as a hard failure. Previously these were silently rolled into the
		// "wrote == 0 → no sensors connected" branch and reported success.
		printError("XA PhysioLogging: %d stream(s) failed to write — see warnings above\n", writeFails);
		return EXIT_FAILURE;
	}
	if (wrote == 0) {
		// Mirror the CMRR case: an XA PhysioLogging payload with no
		// cardiac/respiratory streams (sensors not connected) is not a
		// conversion failure for the user — return success so $? stays 0
		// and the "Converted X of Y" partial-failure message doesn't fire.
		printWarning("XA PhysioLogging: no physio streams written — were sensors connected, or see any per-stream warnings above\n");
		return EXIT_SUCCESS;
	}
	return EXIT_SUCCESS;
}

// ---------------------------------------------------------------------------
// Legacy CMRR Multi-Band (VE11C) PMU support
// ---------------------------------------------------------------------------
// VE11C-era Siemens DICOMs from the CMRR Multi-Band sequence carry physio
// at the same private tag (7FE1,1010) as the XA payload, but the body is a
// raw binary blob rather than gzip-XML. Layout:
//   * The blob is partitioned into N waveforms of equal stride
//     wave_len = AcquisitionNumber * 1024 bytes.
//   * Each waveform begins with a 1024-byte header: data_len (uint32 LE),
//     fname_len (uint32 LE), fname (variable, e.g. "..._PULS.log"), then
//     padding to 1024.
//   * Bytes [1024 .. 1024+data_len) are ASCII log text. Header lines have
//     the form "Key = Value"; sample lines are "<tics> <CHAN> <value> ...";
//     ACQUISITION_INFO waveforms instead carry a 5-column table giving
//     volume/slice/start/finish/echo per scanner trigger.
//
// The output schema is identical to the XA path (same per-stream BIDS
// labels, same `_recording-<label>_physio.tsv.gz` + `.json`), and the
// shared helper xaPhysioWriteStreamFiles writes the actual sidecars. Only
// the parsing differs.

#define kCMRRMaxStreams 8 // PULS, RESP, EXT, ECG, plus headroom for forward-compat

typedef struct {
	char chan[32];	   // "PULS" / "RESP" / "EXT" / "ECG" / "ACQUISITION_INFO"
	const char *label; // BIDS label, e.g. "cardiac"
	long *ticArr;	   // per-sample MDH tics (2.5 ms units)
	double *signal;	   // per-sample value
	int n;			   // sample count
	int cap;		   // backing array capacity
	double dtMs;	   // sample interval, populated from "SampleTime" header (in ms)
	// Physio-event triggers (PULS_TRIGGER / RESP_TRIGGER / EXT_TRIGGER / ECG_TRIGGER)
	// captured from the per-row SIGNAL annotation. Tics are in the same MDH
	// 2.5-ms units as ticArr. Emitted as a DEDICATED `<label>_trigger`
	// column (separate from the scanner-only `trigger` column populated
	// from ACQUISITION_INFO volTics) via the same nearest-sample snap.
	// See cmrrPhysioParseLine for the parse policy.
	long *triggerTics;
	int triggerN;
	int triggerCap;
} TCmrrStream;

// Append one (tic, value) pair to a stream, growing the backing arrays as
// needed. Returns true on success, false on allocation failure.
//
// Realloc safety: each result is committed back into the stream BEFORE
// attempting the next allocation. If the second realloc fails, the first
// is preserved (already in the struct), so the caller's cleanup path
// frees the right pointer rather than a dangling one.
static bool cmrrPhysioAppend(TCmrrStream *st, long tic, double v) {
	if (st->n >= st->cap) {
		int newCap = (st->cap == 0) ? 1024 : st->cap * 2;
		long *t2 = (long *)realloc(st->ticArr, sizeof(long) * newCap);
		if (t2 == NULL)
			return false;
		st->ticArr = t2;
		double *s2 = (double *)realloc(st->signal, sizeof(double) * newCap);
		if (s2 == NULL)
			return false; // st->ticArr already updated; legitimate live ptr.
		st->signal = s2;
		st->cap = newCap;
	}
	st->ticArr[st->n] = tic;
	st->signal[st->n] = v;
	st->n++;
	return true;
}

// Append one physio-event trigger tic to a stream, growing the backing
// array as needed. Returns true on success, false on allocation failure.
// Used for PULS_TRIGGER / RESP_TRIGGER / EXT_TRIGGER / ECG_TRIGGER rows
// whose sentinel VALUE=2048 must NOT enter the sample stream. At emit time
// (cmrrPhysioConvert) these tics are passed to physioBidsEmitStream as a
// SEPARATE channel from the global ACQUISITION_INFO volTics and rasterised
// onto a dedicated `<label>_trigger` TSV column.
static bool cmrrTriggerAppend(TCmrrStream *st, long tic) {
	if (st->triggerN >= st->triggerCap) {
		int newCap = (st->triggerCap == 0) ? 64 : st->triggerCap * 2;
		long *t2 = (long *)realloc(st->triggerTics, sizeof(long) * newCap);
		if (t2 == NULL)
			return false;
		st->triggerTics = t2;
		st->triggerCap = newCap;
	}
	st->triggerTics[st->triggerN++] = tic;
	return true;
}

// Walk one ASCII line of a CMRR log body. Recognises:
//   * "<key> = <value>" lines (LogDataType, SampleTime).
//   * Sample lines: "<tics> <chan> <value> [...]". The channel name is
//     "PULS" / "RESP" / "EXT" / "ECG"; downstream BIDS label is set on
//     first encounter.
//   * ACQUISITION_INFO 5-column trigger lines (volume, slice, acq_start,
//     acq_finish, echo). The parser stores echo==0 entries as volume tics.
//
// Updates `st` (when this is a sample/header line for the current stream)
// or `volTics` (when the current waveform is ACQUISITION_INFO).
//
// `streamHeaderRead` tracks the first 5-column line of an ACQUISITION_INFO
// table — that line is column headers (VOLUME SLICE ACQ_START_TICS ...),
// not data, and must be skipped exactly once.
static void cmrrPhysioParseLine(char *line, TCmrrStream *st,
								long **volTicsP, int *volNP, int *volCapP,
								char *prevVol, bool *streamHeaderRead,
								char payloadUuid[kCMRRMeasurementUuidBufferLength], bool *payloadUuidConflict) {
	// Trim trailing CR / whitespace introduced by the source file's CRLF.
	size_t L = strlen(line);
	while ((L > 0) && ((line[L - 1] == '\r') || (line[L - 1] == '\n') || (line[L - 1] == ' ') || (line[L - 1] == '\t'))) {
		line[L - 1] = '\0';
		L--;
	}
	if (L == 0)
		return;
	// Tokenise on whitespace, capturing up to 5 fields. Anything past 5 is
	// extra trigger metadata we don't need (e.g. "PULS_TRIGGER" tags).
	char *toks[5] = {NULL, NULL, NULL, NULL, NULL};
	int nToks = 0;
	char *p = line;
	while ((nToks < 5) && (*p != '\0')) {
		while ((*p == ' ') || (*p == '\t'))
			p++;
		if (*p == '\0')
			break;
		toks[nToks++] = p;
		while ((*p != '\0') && (*p != ' ') && (*p != '\t'))
			p++;
		if (*p != '\0') {
			*p = '\0';
			p++;
		}
	}
	if (nToks < 3)
		return;
	// "<key> = <value>" — match on the second token being "=".
	if (strcmp(toks[1], "=") == 0) {
		if (strcmp(toks[0], "UUID") == 0) {
			char candidate[kCMRRMeasurementUuidBufferLength];
			if (cmrrParseCanonicalUuid(toks[2], candidate)) {
				if (payloadUuid[0] == '\0')
					strcpy(payloadUuid, candidate);
				else if (strcmp(payloadUuid, candidate) != 0)
					*payloadUuidConflict = true;
			}
		} else if (strcmp(toks[0], "LogDataType") == 0) {
			snprintf(st->chan, sizeof(st->chan), "%s", toks[2]);
			st->label = xaPhysioBidsLabel(toks[2]);
		} else if (strcmp(toks[0], "SampleTime") == 0) {
			st->dtMs = kMDHTicMs * atof(toks[2]); // SampleTime is in MDH-tic units
		}
		return;
	}
	// ACQUISITION_INFO 5-column trigger table, e.g.
	//   "0 0 39008572 39008611 0"  (VOLUME SLICE ACQ_START_TICS ACQ_FINISH_TICS ECHO)
	// First such line is column headers.
	if ((strcmp(st->chan, "ACQUISITION_INFO") == 0) && (nToks == 5)) {
		if (!*streamHeaderRead) {
			*streamHeaderRead = true;
			return;
		}
		// Save only echo==0 to avoid double-counting multi-echo volumes.
		if (strcmp(toks[4], "0") != 0)
			return;
		// Only emit a trigger when the volume number changes — within a
		// volume each slice produces its own row.
		if (strcmp(toks[0], prevVol) == 0)
			return;
		strncpy(prevVol, toks[0], 31);
		prevVol[31] = '\0';
		// strtol+endp (not atol): a non-numeric ACQ_START token would otherwise
		// collapse to tic=0 and be pushed onto the scanner-trigger timeline,
		// silently corrupting volume timing. Matches the PMU sample-line tic
		// parse below. Malformed row → drop (return), same as a negative tic.
		char *endpTic;
		long tic = strtol(toks[2], &endpTic, 10);
		if ((endpTic == toks[2]) || (tic < 0))
			return;
		if (*volNP >= *volCapP) {
			int newCap = (*volCapP == 0) ? 64 : (*volCapP * 2);
			long *tmp = (long *)realloc(*volTicsP, sizeof(long) * newCap);
			if (tmp == NULL)
				return;
			*volTicsP = tmp;
			*volCapP = newCap;
		}
		(*volTicsP)[(*volNP)++] = tic;
		return;
	}
	// PMU sample line: "<tics> <CHAN> <value> [SIGNAL]". Channel must match
	// the LogDataType header parsed earlier — guards against malformed rows
	// inside an ACQUISITION_INFO body or an unknown stream.
	//
	// Trigger-sentinel rows carry a 4th SIGNAL token (PULS_TRIGGER /
	// RESP_TRIGGER / EXT_TRIGGER / ECG_TRIGGER) and use VALUE=2048 as a
	// reserved marker injected at off-grid odd ticks. They must NOT be
	// pushed into the sample stream — otherwise 2048 leaks into the cardiac
	// / respiratory waveform and distorts HR estimation or spectral
	// analysis. Upstream bidsphysio currently *does* push them through
	// (commented "we can ignore" in dcm2bidsphysio.py:213 of
	// https://github.com/cbinyu/bidsphysio @ 96433fec); the Siemens
	// reference physiodcm2tsv.py separates them by row-width
	// (`if len(parts) > 3: trigger_events.append(...) else: values[...]`).
	// We follow the Siemens-reference policy: drop the sample, but keep the
	// trigger tic in st->triggerTics so it can be surfaced at the nearest
	// BIDS sample in a DEDICATED `<label>_trigger` column (separate from
	// the scanner-only `trigger` column populated from ACQUISITION_INFO
	// volTics).
	if ((nToks >= 3) && (st->label != NULL) && (strcmp(toks[1], st->chan) == 0)) {
		char *endp;
		long tic = strtol(toks[0], &endp, 10);
		if ((endp == toks[0]) || (tic < 0))
			return;
		if ((nToks >= 4) && (toks[3] != NULL) && (strstr(toks[3], "_TRIGGER") != NULL)) {
			cmrrTriggerAppend(st, tic);
			return;
		}
		double v = strtod(toks[2], &endp);
		if (endp == toks[2])
			return;
		cmrrPhysioAppend(st, tic, v);
	}
}

// Top-level: re-read the CMRR blob from infname, parse all waveforms,
// rasterise volume tics onto each stream's timeline, and emit BIDS sidecar
// pairs via the existing xaPhysioWriteStreamFiles helper.
static int cmrrPhysioConvert(struct TDICOMdata d, const char *infname,
							 const char *baseName, struct TDCMopts opts) {
	if ((d.xaPhysioOffset <= 0) || (d.xaPhysioBytes < 1024))
		return EXIT_FAILURE;
	// Bound acquNum before the multiply: a malformed/hostile DICOM with a
	// huge AcquisitionNumber would otherwise trigger signed-int overflow on
	// `acquNum * 1024`, then divide-by-(possibly-zero/negative) on the
	// xaPhysioBytes/waveLen and xaPhysioBytes%waveLen checks below. Cap
	// against INT_MAX/1024 so the multiplication is safe; legitimate CMRR
	// payloads have AcquisitionNumber on the order of slice count (<1000).
	if ((d.acquNum < 1) || (d.acquNum > (INT_MAX / 1024)))
		return EXIT_FAILURE;
	int waveLen = d.acquNum * 1024; // bytes per waveform slot in the blob
	if ((d.xaPhysioBytes % waveLen) != 0) {
		printWarning("CMRR PMU payload size %d is not a multiple of (AcquisitionNumber=%d)*1024.\n",
					 d.xaPhysioBytes, d.acquNum);
		return EXIT_FAILURE;
	}
	int nWaves = d.xaPhysioBytes / waveLen;
	if ((nWaves < 1) || (nWaves > kCMRRMaxStreams + 4)) {
		printWarning("CMRR PMU payload reports %d waveforms (suspicious).\n", nWaves);
		return EXIT_FAILURE;
	}
	FILE *f = fopen(infname, "rb");
	if (f == NULL)
		return EXIT_FAILURE;
	fseek(f, d.xaPhysioOffset, SEEK_SET);
	uint8_t *blob = (uint8_t *)malloc(d.xaPhysioBytes);
	if (blob == NULL) {
		fclose(f);
		return EXIT_FAILURE;
	}
	if ((int)fread(blob, 1, d.xaPhysioBytes, f) != d.xaPhysioBytes) {
		free(blob);
		fclose(f);
		return EXIT_FAILURE;
	}
	fclose(f);
	TCmrrStream streams[kCMRRMaxStreams];
	memset(streams, 0, sizeof(streams));
	int nStreams = 0;
	long *volTics = NULL;
	int volN = 0, volCap = 0;
	char payloadUuid[kCMRRMeasurementUuidBufferLength] = {""};
	bool payloadUuidConflict = false;
	for (int w = 0; (w < nWaves) && (nStreams < kCMRRMaxStreams); w++) {
		uint8_t *wave = blob + (size_t)w * (size_t)waveLen;
		uint32_t dataLen = ((uint32_t)wave[0]) +
						   ((uint32_t)wave[1] << 8) +
						   ((uint32_t)wave[2] << 16) +
						   ((uint32_t)wave[3] << 24);
		if (dataLen > (uint32_t)(waveLen - 1024)) {
			printWarning("CMRR waveform %d header reports data_len=%u exceeding slot; skipping.\n", w, dataLen);
			continue;
		}
		// Body is plain ASCII; copy into a NUL-terminated scratch buffer so
		// we can strtok / strstr with no out-of-bounds risk.
		char *body = (char *)malloc((size_t)dataLen + 1);
		if (body == NULL)
			continue;
		memcpy(body, wave + 1024, dataLen);
		body[dataLen] = '\0';
		// Per-waveform parser state. Each waveform is one stream OR the
		// ACQUISITION_INFO trigger table.
		TCmrrStream *st = &streams[nStreams];
		memset(st, 0, sizeof(*st));
		st->dtMs = kMDHTicMs; // fallback if SampleTime header is missing
		bool streamHeaderRead = false;
		char prevVol[32] = "";
		// Walk lines in place. Replace each '\n' with '\0' temporarily so
		// the line-parser sees a regular C string.
		char *lineStart = body;
		for (uint32_t i = 0; i <= dataLen; i++) {
			if ((i == dataLen) || (body[i] == '\n')) {
				body[i] = '\0';
				cmrrPhysioParseLine(lineStart, st, &volTics, &volN, &volCap, prevVol, &streamHeaderRead, payloadUuid, &payloadUuidConflict);
				lineStart = body + i + 1;
			}
		}
		free(body);
		if (strcmp(st->chan, "ACQUISITION_INFO") == 0) {
			// Volume tics already collected via the line parser; nothing
			// further to do for this slot. The stream object itself is
			// recycled. (triggerTics is always NULL on ACQUISITION_INFO —
			// the parser's *_TRIGGER branch keys on st->chan matching a
			// PULS/RESP/EXT/ECG label and is unreachable for the
			// ACQUISITION_INFO waveform.)
			free(st->ticArr);
			free(st->signal);
			free(st->triggerTics);
			memset(st, 0, sizeof(*st));
			continue;
		}
		if ((st->label == NULL) || (st->n < 2)) {
			if (opts.isVerbose)
				printMessage("CMRR waveform %d (%s) has %d samples or no BIDS mapping; skipping.\n",
							 w, st->chan, st->n);
			free(st->ticArr);
			free(st->signal);
			free(st->triggerTics);
			memset(st, 0, sizeof(*st));
			continue;
		}
		nStreams++;
	}
	int wrote = 0;
	int writeFails = 0; // M1: tally attempts that hit a write/alloc failure
	char phoenixUuid[kCMRRMeasurementUuidBufferLength] = {""};
#ifdef myReadAsciiCsa
	if ((d.manufacturer == kMANUFACTURER_SIEMENS) && (d.CSA.SeriesHeader_offset > 0) && (d.CSA.SeriesHeader_length > 0)) {
		// wipMemBlock is 64 KB and this static inlines into saveDcm2NiiCore, so a
		// stack array here is charged to every conversion, not just physio DICOMs.
		char *wipMemBlock = (char *)malloc(kDICOMStrExtraLarge);
		if (wipMemBlock != NULL) {
			float shimSetting[8];
			char protocolName[kDICOMStrLarge], fmriExternalInfo[kDICOMStrLarge], coilID[kDICOMStrLarge], consistencyInfo[kDICOMStrLarge], coilElements[kDICOMStrLarge], pulseSequenceDetails[kDICOMStrLarge];
			TCsaAscii csaAscii;
			siemensCsaAscii(infname, &csaAscii, d.CSA.SeriesHeader_offset, d.CSA.SeriesHeader_length, shimSetting, coilID, consistencyInfo, coilElements, pulseSequenceDetails, fmriExternalInfo, protocolName, wipMemBlock);
			cmrrUuidFromWipMemBlock(wipMemBlock, pulseSequenceDetails, phoenixUuid);
			free(wipMemBlock);
		}
	}
#endif
	char resolvedUuid[kCMRRMeasurementUuidBufferLength];
	TCmrrUuidResolution uuidResolution = cmrrResolveMeasurementUuid(phoenixUuid, payloadUuid, payloadUuidConflict, resolvedUuid);
	if (uuidResolution == kCmrrUuidConflict)
		printWarning("CMRR PMU contains conflicting measurement UUIDs; omitting CMRRMeasurementUUID.\n");
	const char *outputUuid = (uuidResolution == kCmrrUuidResolved) ? cmrrUuidForOutput(resolvedUuid, opts.isAnonymizeBIDS, opts.isOmitPiiBIDS) : NULL;
	for (int s = 0; s < nStreams; s++) {
		TCmrrStream *st = &streams[s];
		physioBidsSortByTic(st->ticArr, st->signal, st->n);
		// Sample interval: prefer the SampleTime header (exact rate from
		// scanner) and fall back to span/(N-1) only if the header was
		// missing or non-positive.
		double spanMs = (double)(st->ticArr[st->n - 1] - st->ticArr[0]) * kMDHTicMs;
		double dtMs = (st->dtMs > 0.0) ? st->dtMs
									   : (spanMs / (double)(st->n - 1));
		if (dtMs <= 0.0) {
			printWarning("CMRR stream %s has non-positive sample interval; skipping.\n", st->chan);
			continue;
		}
		double sampFreq = 1000.0 / dtMs;
		// Pass scanner volume triggers (volTics) and per-stream physio-event
		// triggers (st->triggerTics) to the emitter as TWO separate channels.
		// The BIDS-canonical `trigger` column keeps scanner-only semantics
		// (matching bidsphysio and the spec's "scanner trigger signal"
		// description); the physio peaks land in a parallel `<label>_trigger`
		// column (e.g. `cardiac_trigger`, `respiratory_trigger`) so HRV /
		// RETROICOR consumers can pick them up while volume-trigger consumers
		// keep reading column 2 unchanged.
		//
		// peakLabel is built per stream from the BIDS label + "_trigger" —
		// "cardiac_trigger" for PULS, "respiratory_trigger" for RESP,
		// "ecg_trigger" for ECG. EXT is a special case: its BIDS label is
		// already "external_trigger" (the entire channel is a TTL pulse
		// train), so we use "_peak" as the suffix to avoid the awkward
		// "external_trigger_trigger".
		char peakLabel[64];
		const char *peakLabelPtr = NULL;
		if ((st->label != NULL) && (st->triggerN > 0)) {
			const char *suffix = (strcmp(st->chan, "EXT") == 0) ? "_peak" : "_trigger";
			snprintf(peakLabel, sizeof(peakLabel), "%s%s", st->label, suffix);
			peakLabelPtr = peakLabel;
		}
		PhysioEmitStatus stStat = physioBidsEmitStream(baseName, st->label, st->ticArr,
													   st->signal, st->n,
													   dtMs, sampFreq,
													   volTics, volN,
													   st->triggerTics, st->triggerN, peakLabelPtr,
													   opts.gzLevel, outputUuid);
		if (stStat == kPhysioEmitOk)
			wrote++;
		else if (stStat == kPhysioEmitFailed)
			writeFails++;
	}
	for (int s = 0; s < kCMRRMaxStreams; s++) {
		free(streams[s].ticArr);
		free(streams[s].signal);
		free(streams[s].triggerTics);
	}
	free(volTics);
	free(blob);
	if (writeFails > 0) {
		// Audit 2026-06-11 M1: any stream attempted but failed to write
		// (raster OOM, JSON alloc, fopen, short fwrite, deflate) propagates
		// as a hard failure. Previously these were silently rolled into the
		// "wrote == 0 → no sensors connected" branch and reported success.
		printError("CMRR PMU: %d stream(s) failed to write — see warnings above\n", writeFails);
		return EXIT_FAILURE;
	}
	if (wrote == 0) {
		// CMRR records the slice-timing companion (ACQUISITION_INFO) for
		// every physio-capable acquisition even when the patient is not
		// connected to the pulse/respiration belts, so this case means the
		// (7FE1,1010) blob contains only the Info.log slice-timing table
		// with no PULS / RESP / ECG / EXT streams. Reporting it as a
		// conversion failure (kEXIT_SOME_OK_SOME_BAD) misleads downstream
		// scripts checking $?; return success and let the user decide.
		printWarning("CMRR PMU: no physio streams written — were sensors connected, or see any per-stream warnings above\n");
		return EXIT_SUCCESS;
	}
	return EXIT_SUCCESS;
}

static const char *mrsManufacturerStr(int m);

// -n -2: series listing for front ends (pick series, refuse mixed exams) without decoding pixels.
// The file is a JSON array that stays valid after every append: "[]" -> "[{..}]" -> "[{..},\n{..}]".
static void seriesListJSONPath(char *fn, size_t n, const char *outdir) {
	snprintf(fn, n, "%s%cdcm2niix_series.json", outdir, kPathSeparator);
}

// The value -n compares, as in saveDcm2NiiCore: CRC + (sub-series or echo - 1) / 10.
static double seriesSelectValue(const struct TDICOMdata *d, int segVol) {
	int segVolEcho = segVol;
	if ((d->echoNum > 1) && (segVolEcho <= 0))
		segVolEcho = d->echoNum + 1;
	double v = (double)d->seriesUidCrc;
	if (segVolEcho > 0)
		v += ((double)segVolEcho - 1.0) / 10.0;
	return v;
}

static bool isSeriesSelected(const struct TDICOMdata *d, int segVol, const struct TDCMopts &opts) {
	for (int i = 0; i < opts.numSeries; i++)
		if (isSameDouble(opts.seriesNumber[i], seriesSelectValue(d, segVol)))
			return true;
	return false;
}

static int seriesListJSONAppend(int nConvert, struct TDCMsort dcmSort[], struct TDICOMdata dcmList[], struct TSearchList *nameList, struct TDCMopts opts, int segVol) {
	struct TDICOMdata *d = &dcmList[dcmSort[0].indx];
	if (strlen(d->protocolName) < 1)
		rescueProtocolName(d, nameList->str[dcmSort[0].indx]);
	setBids(d, nameList->str[dcmSort[0].indx], nConvert, 0);
	char crc[64]; // the exact value -n accepts; differs from the -n -1 text "CRC.N" once N >= 10
	double crcValue = seriesSelectValue(d, segVol);
	if (crcValue == (double)d->seriesUidCrc)
		snprintf(crc, sizeof(crc), "%u", d->seriesUidCrc);
	else
		snprintf(crc, sizeof(crc), "%.1f", crcValue);
	const char *modality[] = {"", "CR", "CT", "MR", "PT", "US", "SEG", "RTDOSE", "MG"}; // kMODALITY_* order
	cJSON *o = cJSON_CreateObject();
	cJSON_AddStringToObject(o, "CRC", crc);
	cJSON_AddNumberToObject(o, "SeriesNumber", (double)d->seriesNum);
	cJSON_AddStringToObject(o, "SeriesDescription", d->seriesDescription);
	cJSON_AddStringToObject(o, "ProtocolName", d->protocolName);
	if ((d->modality > 0) && (d->modality <= kMODALITY_MG))
		cJSON_AddStringToObject(o, "Modality", modality[d->modality]);
	cJSON_AddStringToObject(o, "Manufacturer", mrsManufacturerStr(d->manufacturer));
	cJSON_AddStringToObject(o, "ImageType", d->imageType);
	cJSON_AddNumberToObject(o, "Files", nConvert);
	cJSON_AddNumberToObject(o, "Rows", d->xyzDim[2]);
	cJSON_AddNumberToObject(o, "Columns", d->xyzDim[1]);
	if (!opts.isAnonymizeBIDS) { // persistent source links, as in the sidecar
		cJSON_AddStringToObject(o, "StudyInstanceUID", d->studyInstanceUID);
		cJSON_AddStringToObject(o, "SeriesInstanceUID", d->seriesInstanceUID);
	}
	if (!opts.isAnonymizeBIDS && !opts.isOmitPiiBIDS)
		cJSON_AddStringToObject(o, "PatientID", d->patientID);
	if (strlen(d->CSA.bidsDataType) > 0) {
		const char *bg[] = {d->CSA.bidsDataType, d->CSA.bidsEntitySuffix};
		cJSON_AddItemToObject(o, "BidsGuess", cJSON_CreateStringArray(bg, 2));
	}
	char *txt = cJSON_PrintUnformatted(o);
	cJSON_Delete(o);
	if (txt == NULL)
		return EXIT_FAILURE;
	char fn[2048];
	seriesListJSONPath(fn, sizeof(fn), opts.outdir);
	FILE *fp = fopen(fn, "r+b");
	int ok = (fp != NULL) && (fseek(fp, 0, SEEK_END) == 0);
	long len = ok ? ftell(fp) : -1;
	ok = ok && (len >= 3) && (fseek(fp, len - 2, SEEK_SET) == 0); // overwrite the trailing "]\n"
	ok = ok && (fprintf(fp, "%s%s]\n", (len > 3) ? ",\n" : "", txt) > 0);
	if (fp)
		ok = (fclose(fp) == 0) && ok;
	cJSON_free(txt);
	for (int i = 0; i < nConvert; ++i)
		dcmList[dcmSort[i].indx].converted2NII = 1;
	if (!ok) { // fail closed: never leave a listing that silently omits series
		remove(fn);
		printError("Unable to append series listing %s\n", fn);
	}
	return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

int saveDcm2NiiCore(int nConvert, struct TDCMsort dcmSort[], struct TDICOMdata dcmList[], struct TSearchList *nameList, struct TDCMopts opts, struct TDTI4D *dti4D, int segVol) {
	if (opts.numSeries == kSeriesListJSON)
		return seriesListJSONAppend(nConvert, dcmSort, dcmList, nameList, opts, segVol);
#if 0
#ifdef USING_DCM2NIIXFSWRAPPER
	double seriesNum = (double) dcmList[dcmSort[0].indx].seriesUidCrc;
	int segVolEcho = segVol;
	if ((dcmList[dcmSort[0].indx].echoNum > 1) && (segVolEcho <= 0))
		segVolEcho = dcmList[dcmSort[0].indx].echoNum + 1;
	if (segVolEcho > 0)
		seriesNum = seriesNum + ((double)segVolEcho - 1.0) / 10.0;

	if (!isSameDouble(opts.seriesNumber[0], seriesNum))
		return EXIT_SUCCESS;
#endif
#endif

	// Siemens PMU short-circuit. The DICOM is a Raw Data Storage SOP
	// carrying a physio payload at (7FE1,1010) — either a gzip-XML XA-line
	// PhysioLogging document or a legacy CMRR Multi-Band binary blob. In
	// both cases skip the NIfTI machinery and emit BIDS physio sidecars
	// directly. nii_createFilename is invoked on a local TDICOMdata copy
	// with isRawDataStorage suppressed so the "_Raw" suffix doesn't pollute
	// the BIDS `_recording-<label>_physio` filename.
	{
		uint64_t pIdx = dcmSort[0].indx;
		if (dcmList[pIdx].isXAPhysio || dcmList[pIdx].isCMRRPhysio) {
			// this writer runs before the -n filter below: -n -1 converts nothing, -n CRC only the listed series
			if ((opts.numSeries < 0) || ((opts.numSeries > 0) && !isSeriesSelected(&dcmList[pIdx], segVol, opts)))
				return EXIT_SUCCESS;
			// Discard SBRef physio. The SBRef (single-band reference) is a
			// single-volume calibration acquisition; its paired physio
			// recording is useless for time-series physio modelling
			// (RETROICOR etc.) and downstream tools (fmriprep) pair physio
			// with the multi-volume BOLD, not the SBRef. Siemens XA-line
			// protocols that bundle a legacy CMRR multiband SBRef alongside
			// a Siemens product BOLD emit BOTH an SBRef physio AND a BOLD
			// physio with overlapping BIDS stems; keeping the SBRef physio
			// would either collide (same stem after reproin parsing strips
			// the SeriesDescription suffix) or clutter the tree. Detection:
			// the source SeriesDescription includes the "_SBRef" substring
			// (Siemens convention; matches the same signal we use to
			// classify the imaging SBRef at line ~8436).
			//
			// Note on naming vs format: the SeriesDescription suffix
			// ("_PhysioLog" / "_SBRef_PMU") reflects the SOURCE acquisition's
			// role, not the (7FE1,1010) payload binary format. On Siemens
			// XA60 we observe a "_PhysioLog"-suffixed series carrying CMRR
			// PMU binary (parser sets isCMRRPhysio=true via the validated
			// log-fname sniff) and a "_SBRef_PMU"-suffixed series carrying
			// gzip-XML PhysioLog (parser sets isXAPhysio=true via the gzip
			// magic). The discard gate is therefore on SeriesDescription,
			// not on the isXAPhysio/isCMRRPhysio format flags.
			if (strstr(dcmList[pIdx].seriesDescription, "_SBRef") != NULL) {
				if (opts.isVerbose > 0)
					printMessage("Skipping SBRef physio series %ld (%s); the paired BOLD physio is the time-series source\n", dcmList[pIdx].seriesNum, dcmList[pIdx].seriesDescription);
				return EXIT_SUCCESS;
			}
			struct TDICOMdata dPhysio = dcmList[pIdx];
			dPhysio.isRawDataStorage = false;
			// The stem can equal an imaging name: apply -w to the physio outputs, not the image
			struct TDCMopts nameOpts = opts;
			nameOpts.nameConflictBehavior = kNAME_CONFLICT_NONE;
			char baseName[PATH_MAX] = {""};
			if ((nii_createFilename(dPhysio, baseName, nameOpts) == EXIT_FAILURE) || (strlen(baseName) < 1))
				return EXIT_FAILURE; // an empty stem would write into the working directory
			if (physioExists(baseName)) {
				if (opts.nameConflictBehavior == kNAME_CONFLICT_SKIP) {
					printWarning("Skipping existing physio %s_recording-*\n", baseName);
					return EXIT_FAILURE;
				}
				if (opts.nameConflictBehavior == kNAME_CONFLICT_ADD_SUFFIX) {
					size_t len = strlen(baseName);
					char c = 'a';
					for (; (c <= 'z') && (len + 1 < sizeof(baseName)); c++) {
						baseName[len] = c;
						baseName[len + 1] = '\0';
						if (!physioExists(baseName))
							break;
					}
					if ((c > 'z') || (len + 1 >= sizeof(baseName))) {
						printError("Too many physio recordings with the name %.*s\n", (int)len, baseName);
						return EXIT_FAILURE;
					}
				} // -w 1: the writers replace their files
			}
			if (dcmList[pIdx].isXAPhysio)
				return xaPhysioConvert(dcmList[pIdx], nameList->str[pIdx], baseName, opts);
			return cmrrPhysioConvert(dcmList[pIdx], nameList->str[pIdx], baseName, opts);
		}
	}

	bool iVaries = intensityScaleVaries(nConvert, dcmSort, dcmList);
	bool bppVaries = false;
	if (iVaries)
		bppVaries = bitDepthVaries(nConvert, dcmSort, dcmList);
	float *sliceMMarray = NULL; // only used if slices are not equidistant
	uint64_t indx = dcmSort[0].indx;
	uint64_t indx0 = dcmSort[0].indx;
	// uint64_t indx1 = indx0;
	// if (nConvert > 1)
	//	indx1 = dcmSort[1].indx;
	uint64_t indxEnd = dcmSort[nConvert - 1].indx;
	// issue 616: not enhanced DICOMs: infer these arrays from multiple volumes.
	// Reset ONLY the BEP009/PET sentinel arrays + the two repetition-time
	// scalars here. Do NOT call initTDTI4D() at this site: by this point the
	// enhanced/multiframe parser (and PAR/REC) has ALREADY populated dti4D, and
	// dti4D->sliceOrder[0], dti4D->intenScale[0] and dti4D->triggerDelayTime[0]
	// are LIVE per-frame data consumed downstream — they gate enhanced
	// per-slice reordering (nii_loadImgXLCore, nii_dicom.cpp ~4430), per-slice
	// intensity rescale (nii_dicom.cpp ~3663) and ASL post-label delays.
	// Clobbering them scrambles Philips/Canon enhanced 4D output (the
	// regression introduced by commit 54fe303, which over-broadened this reset
	// via the initTDTI4D helper). The high-slice-count CT path (issue #1015) is
	// unaffected: those sentinels are reset by the parser per file, and only
	// the 4 PET arrays need clearing here.
	dti4D->repetitionTimeInversion = 0.0;  // only set for Siemens and GE 3D T1 "TR"
	dti4D->repetitionTimeExcitation = 0.0; // only set for Philips 3D T1 "TR"
	if (nConvert > 0) {
		dti4D->volumeOnsetTime[0] = -1;
		dti4D->decayFactor[0] = -1;
		dti4D->frameDuration[0] = -1;
		dti4D->frameReferenceTime[0] = -1;
	}
	if ((strlen(dcmList[indx0].patientOrient) < 3) && (!dcmList[indx0].isMicroscopy))
		printWarning("Patient Position (0018,5100) not specified (issue 642).\n");
	if (dcmList[indx0].isQuadruped)
		printWarning("Anatomical Orientation Type (0010,2210) is QUADRUPED: rotate coordinates accordingly (issue 642)\n");
#ifdef newTilt																																								 // see issue 254
	if (((nConvert > 1) || (dcmList[indx0].xyzDim[3] > 1)) && ((dcmList[indx0].modality == kMODALITY_CT) || (dcmList[indx0].isXRay) || (dcmList[indx0].gantryTilt > 0.0))) { // issue372: enhanced DICOMs can also have gantry tilt
		dcmList[indx0].gantryTilt = computeGantryTiltPrecise(dcmList[indx0], dcmList[indxEnd], opts.isVerbose);
		if (isnan(dcmList[indx0].gantryTilt))
			return EXIT_FAILURE;
	}
#endif // newTilt see issue 254
	if (dcmList[indx0].isPrivateCreatorRemap)
		printWarning("PrivateCreator remapping detected. DICOMs are not archival quality (issue 435).\n");
	if (dcmList[indx0].isScaleVariesEnh) // issue363
		iVaries = true;
	if ((dcmList[indx].isXA10A) && (dcmList[indx].CSA.mosaicSlices < 0)) {
		printMessage("Siemens XA10 Mosaics are not primary images and lack vital data.\n");
		printMessage(" See https://github.com/rordenlab/dcm2niix/issues/236\n");
#ifdef mySaveXA10Mosaics
		int n;
		printMessage("INPUT REQUIRED FOR %s\n", dcmList[indx].imageBaseName);
		printMessage("PLEASE ENTER NUMBER OF SLICES IN MOSAIC:\n");
		scanf("%d", &n);
		for (int i = 0; i < nConvert; i++)
			dcmList[dcmSort[i].indx].CSA.mosaicSlices = n;
#endif
	}
	bool isSkip = false;
	if (opts.isIgnoreDerivedAnd2D && dcmList[indx].isDerived) {
		isSkip = true;
	}
	if ((opts.isIgnoreDerivedAnd2D) && ((dcmList[indx].isLocalizer) || (strcmp(dcmList[indx].sequenceName, "_tfl2d1") == 0) || (strcmp(dcmList[indx].sequenceName, "_fl3d1_ns") == 0) || (strcmp(dcmList[indx].sequenceName, "_fl2d1") == 0))) {
		isSkip = true;
	}
	if ((opts.isIgnoreDerivedAnd2D) && ((strcmp(dcmList[indx].sequenceName, "*tfl2d1") == 0) || (strcmp(dcmList[indx].sequenceName, "*fl3d1_ns") == 0) || (strcmp(dcmList[indx].sequenceName, "*fl2d1") == 0))) {
		isSkip = true;
	} // issue398 old versions of dcm2niix converted "*" to "_" as it is an illegal filename, modern versions preserve
	if ((opts.isIgnoreDerivedAnd2D) && (nConvert < 2) && (dcmList[indx].CSA.mosaicSlices < 2) && (dcmList[indx].xyzDim[3] < 2)) {
		isSkip = true;
	}
	if (isSkip) {
		if (opts.isVerbose > 1) {
			printMessage("Ignoring 2D/derived/localizer image of series %ld %s\n", dcmList[indx].seriesNum, nameList->str[indx]);
		}
		return EXIT_SUCCESS;
	}
	if (dcmList[indx].manufacturer == kMANUFACTURER_UNKNOWN)
		printWarning("Unable to determine manufacturer (0008,0070), so conversion is not tuned for vendor.\n");
#ifdef myForce3DPhaseRealImaginary // compiler option: segment each phase/real/imaginary map
	bool saveAs3D = dcmList[indx].isHasPhase || dcmList[indx].isHasReal || dcmList[indx].isHasImaginary;
#else
	bool saveAs3D = false;
#endif

#ifdef USING_DCM2NIIXFSWRAPPER
	std::vector<float> ascalefactors;
	mrifsStruct.tdicomData = dcmList[indx]; // first in sorted list dcmSort
	// dcmList[indx] owns its heap-allocated deID_CS[] (freed in
	// nii_loadDirCore's cleanup). The shallow copy here would otherwise
	// expose a dangling pointer once dcmList is freed. Issue #877.
	mrifsStruct.tdicomData.deID_CS = NULL;
	mrifsStruct.tdicomData.deID_CS_n = 0;
	// isMrsRef is a plain bool that saveDcm2NiiMRS may flip true on the
	// standalone water-reference path. Reset on shallow-copy retention so
	// future MRS-aware dump-mode work doesn't inherit stale state (audit
	// 2026-06-07 H2 follow-up; defensive — current dump-mode short-circuits
	// before MRS dispatch).
	mrifsStruct.tdicomData.isMrsRef = false;
#endif

	struct nifti_1_header hdr0 = {0};

	if ((iVaries) && (dcmList[indx].manufacturer != kMANUFACTURER_PHILIPS) && (!opts.isPhilipsFloatNotDisplayScaling)) {
		printWarning("Variance of DICOM slope/intercept is being ignored due to use of the `-p n` option.\n");
		iVaries = false;
	}
	if ((iVaries) && (opts.isIgnoreIntensityScaling)) {
		printWarning("Variance of DICOM slope/intercept is being ignored due to use of the `-p o` option.\n");
		iVaries = false;
	}
	if ((dcmList[indx].modality == kMODALITY_RTDOSE) && ((opts.saveFormat == kSaveFormatMGH) || (opts.saveFormat == kSaveFormatNRRD)))
		iVaries = true; // MGH has no scaling field and NRRD readers ignore oldmin/oldmax: store dose as float; after -p overrides
	unsigned char *img = nii_loadImgXL(nameList->str[indx], &hdr0, dcmList[indx], iVaries, opts.compressFlag, opts.isVerbose, dti4D);
	if (strlen(opts.imageComments) > 0) {
		for (int i = 0; i < 24; i++)
			hdr0.aux_file[i] = 0; // remove dcm.imageComments
		snprintf(hdr0.aux_file, 24, "%s", opts.imageComments);
	}
	if (opts.isVerbose)
		printMessage("Converting %s\n", nameList->str[indx]);
	if (img == NULL)
		return EXIT_FAILURE;
	size_t imgsz = nii_ImgBytes(hdr0);
	unsigned char *imgM = (unsigned char *)malloc(imgsz * (uint64_t)nConvert);
	memcpy(&imgM[0], &img[0], imgsz);
	free(img);

#ifdef USING_DCM2NIIXFSWRAPPER
	printMessage("load Image %s\n", nameList->str[indx]);
#endif
	// printMessage(" %d %d %d %d %lu\n", hdr0.dim[1], hdr0.dim[2], hdr0.dim[3], hdr0.dim[4], (unsigned long)[imgM length]);
	bool isHasOverlay = dcmList[indx0].isHasOverlay;
	bool isDerived = dcmList[indx0].isDerived;
	if (nConvert > 1) {
		// next: detect trigger time see example https://www.slicer.org/wiki/Documentation/4.4/Modules/MultiVolumeExplorer
		double triggerDx = dcmList[dcmSort[nConvert - 1].indx].triggerDelayTime - dcmList[indx0].triggerDelayTime;
		if ((triggerDx > 0.0) && (dcmList[indx0].aslFlags == kASL_FLAG_NONE)) // issue 384, issue533
			dcmList[indx0].triggerDelayTime = triggerDx;
		// next: determine gantry tilt
		if (dcmList[indx0].gantryTilt != 0.0f)
			printWarning("Note these images have gantry tilt of %g degrees (manufacturer ID = %d)\n", dcmList[indx0].gantryTilt, dcmList[indx0].manufacturer);
		if (hdr0.dim[3] < 2) {
			// stack volumes with multiple acquisitions
			int nAcq = 1;
			// Next line works in theory, but fails with Siemens CT that saves pairs of slices as acquisitions, see example "testSiemensStackAcq"
			//  nAcq = 1+abs( dcmList[dcmSort[nConvert-1].indx].acquNum-dcmList[indx0].acquNum);
			// therefore, the 'same position' is the most robust solution in the real world.
			if ((dcmList[indx0].manufacturer == kMANUFACTURER_SIEMENS) && (isSameFloat(dcmList[indx0].TR, 0.0f))) {
				nConvert = siemensCtKludge(nConvert, dcmSort, dcmList);
			}
			// resolve GE discrepancy between tags 0020,1002; 0021,104F; 0054,0081
			//  e.g. T1 scans can be interpolated in the slice direction, so choose large number
			//  EPI can report total number of slices (dim3*dim4), so choose smaller number
			if ((nAcq == 1) && (dcmList[indx0].locationsInAcquisitionConflict > 0) && ((nConvert % dcmList[indx0].locationsInAcquisitionConflict) == 0)) {
				// printMessage(" >>>%d %d %d %d\n", nAcq, nConvert, dcmList[indx0].locationsInAcquisitionConflict, dcmList[indx0].locationsInAcquisition);
				nAcq = 0;
				for (int i = 0; i < nConvert; i++)
					if (isSamePosition(dcmList[dcmSort[0].indx], dcmList[dcmSort[i].indx]))
						nAcq++;
				int nAcqConflict = nConvert / dcmList[indx0].locationsInAcquisitionConflict;
				if (nAcq == nAcqConflict) {
					printMessage("Resolved discrepancy between tags (0020,1002; 0021,104F; 0054,0081)\n");
					dcmList[indx0].locationsInAcquisition = dcmList[indx0].locationsInAcquisitionConflict;
				}
			}
			if ((nConvert > 1) && (nAcq == 1) && (dcmList[indx0].locationsInAcquisition > 0)) {
				if ((nConvert % dcmList[indx0].locationsInAcquisition) == 0)
					nAcq = nConvert / dcmList[indx0].locationsInAcquisition;
				else if (dcmList[indx0].imagesInAcquisitionGE > 0)
					printMessage("There appear to be missing DICOM images, expected %d images (%d spatial positions per volume) but found %d.\n", dcmList[indx0].imagesInAcquisitionGE, dcmList[indx0].locationsInAcquisition, nConvert);
				else if (dcmList[indx0].isImagesInAcqGE)
					printMessage("There appear to be missing DICOM images, expected %d images but found %d.\n", dcmList[indx0].locationsInAcquisition, nConvert);
				else
					printMessage("There appear to be missing DICOM images, expected %d spatial positions per volume but found %d slices.\n", dcmList[indx0].locationsInAcquisition, nConvert);
			}
			// end validate number of spatial volumes: check that number of times a spatial position is repeated matches number of 3D volumes in 4D dataset
			int nSamePos = 0;
			for (int i = 0; i < nConvert; i++)
				if (isSamePosition(dcmList[dcmSort[0].indx], dcmList[dcmSort[i].indx]))
					nSamePos++;
			if ((nAcq < 2) && (nSamePos > 0))
				nAcq = nSamePos;
			if (nAcq > nSamePos) { // issue556
				if ((dcmList[indx0].manufacturer == kMANUFACTURER_GE) && (dcmList[indx0].zThick > dcmList[indx0].xyzMM[3])) {
					int zipFactor = (int)roundf(dcmList[indx0].zThick / dcmList[indx0].xyzMM[3]);
					if (zipFactor > 1) {
						nAcq = nSamePos;
						dcmList[dcmSort[0].indx].interp3D = zipFactor;
					}
				}
			}
			if ((nAcq != nSamePos) && (!isDerived)) // Siemens Derived FA-RGB images have bogus spatial data
				printWarning("Expected %d volumes but found spatial position repeats %d times.\n", nAcq, nSamePos);
			// end validate number of spatial volumes
			if ((nAcq > 1) && ((nConvert / nAcq) > 1) && ((nConvert % nAcq) == 0)) {
				hdr0.dim[3] = nConvert / nAcq;
				hdr0.dim[4] = nAcq;
				hdr0.dim[0] = 4;
				// GE MR30+ without (0021,104F): ImagesInAcquisition (0020,1002) is the image total, not a per-volume count; the check above reports it
				if ((dcmList[indx0].locationsInAcquisition > 0) && (dcmList[indx0].locationsInAcquisition != hdr0.dim[3]) && (!dcmList[indx0].isImagesInAcqGE))
					printMessage("There appear to be missing DICOM images, expected %d spatial positions per volume but found %d.\n", dcmList[indx0].locationsInAcquisition, hdr0.dim[3]);
			} else if ((dcmList[indx0].isXA10A) && (nConvert > nAcq) && (nAcq > 1)) {
				nAcq -= 1;
				hdr0.dim[3] = nConvert / nAcq;
				hdr0.dim[4] = nAcq;
				hdr0.dim[0] = 4;
				if ((nAcq > 1) && (nConvert != nAcq)) {
					printMessage("Slice positions repeated, but number of slices (%d) not divisible by number of repeats (%d): converting only complete volumes.\n", nConvert, nAcq);
				}
			} else {
				hdr0.dim[3] = nConvert;
				if ((nAcq > 1) && (nConvert != nAcq)) {
					printMessage("Slice positions repeated, but number of slices (%d) not divisible by number of repeats (%d): missing images?\n", nConvert, nAcq);
					if (dcmList[indx0].locationsInAcquisition > 0)
						printMessage("Hint: expected %d locations\n", dcmList[indx0].locationsInAcquisition);
				}
			}
			// next options removed: features now thoroughly detected in nii_loadDir()
			for (int i = 0; i < nConvert; i++) { // make sure 1st volume describes shared features
				if (dcmList[dcmSort[i].indx].isHasOverlay)
					isHasOverlay = true;
				if (dcmList[dcmSort[i].indx].isCoilVaries)
					dcmList[indx0].isCoilVaries = true;
				if (dcmList[dcmSort[i].indx].isMultiEcho)
					dcmList[indx0].isMultiEcho = true;
				if (dcmList[dcmSort[i].indx].isNonParallelSlices)
					dcmList[indx0].isNonParallelSlices = true;
				if (dcmList[dcmSort[i].indx].isHasPhase)
					dcmList[indx0].isHasPhase = true;
				if (dcmList[dcmSort[i].indx].isHasReal)
					dcmList[indx0].isHasReal = true;
				if (dcmList[dcmSort[i].indx].isHasImaginary)
					dcmList[indx0].isHasImaginary = true;
			}
			// next: detect variable inter-volume time https://github.com/rordenlab/dcm2niix/issues/184
			// if ((nConvert > 1) && ((dcmList[indx0].modality == kMODALITY_PT)|| (opts.isForceOnsetTimes))) {
			if ((nConvert > 1) && ((dcmList[indx0].modality == kMODALITY_PT) || ((opts.isForceOnsetTimes) && (dcmList[indx0].manufacturer != kMANUFACTURER_GE)))) {
				if (((dcmList[indx0].modality == kMODALITY_PT) && (dcmList[indx0].frameReferenceTime >= 0.0)) || (dcmList[dcmSort[0].indx].manufacturer == kMANUFACTURER_PHILIPS)) { // PT: issue 577
					ensureSequentialSlicePositions(hdr0.dim[3], hdr0.dim[4], dcmSort, dcmList, opts.isVerbose);																		 // issue529
					indx0 = dcmSort[0].indx;
				}
				// printf("Bogo529\n"); return EXIT_SUCCESS;
				// note: GE 0008,0032 unreliable, see mb=6 data from sw27.0 20201026
				// issue 407
				int nTR = 0;
				double seriesSec = -1.0;
				if ((dcmList[indx0].modality == kMODALITY_PT) && (dcmList[indx0].seriesTime > 0.0))
					seriesSec = dicomTimeToSec(dcmList[indx0].seriesTime);
				for (int i = 0; i < nConvert; i++)
					if (isSamePosition(dcmList[indx0], dcmList[dcmSort[i].indx])) {
						dti4D->frameDuration[nTR] = dcmList[dcmSort[i].indx].frameDuration;
						dti4D->frameReferenceTime[nTR] = dcmList[dcmSort[i].indx].frameReferenceTime;
						// issue 983: PET FrameTimesStart is AcquisitionTime relative to SeriesTime (TimeZero)
						if (seriesSec >= 0) {
							double acqSec = dicomTimeToSec(dcmList[dcmSort[i].indx].acquisitionTime);
							double tStart = (acqSec >= 0) ? (acqSec - seriesSec) : -1.0;
							if (tStart < 0)
								tStart = 0;
							dti4D->volumeOnsetTime[nTR] = tStart;
							dti4D->decayFactor[nTR] = dcmList[dcmSort[i].indx].decayFactor;
						}
						nTR += 1;
						if (nTR >= kMaxDTI4D)
							break;
					}
				// Some scanners (e.g. GE Discovery LS dynamic PET) stamp every frame with
				// one AcquisitionTime, which would make every FrameTimesStart identical
				// (all 0). FrameReferenceTime still varies per frame. GE writes it as the
				// frame start; other vendors use the midpoint or the DICOM Tave
				// (PS3.3 C.8.9.4.1.5), so for them omit FrameTimesStart rather than
				// write wrong values.
				if ((dcmList[indx0].modality == kMODALITY_PT) && (seriesSec >= 0) && (nTR > 1) && (dti4D->frameReferenceTime[0] >= 0.0)) {
					bool isSameOnset = true;
					bool isFrtVaries = false;
					for (int v = 1; v < nTR; v++) {
						if (!isSameFloatGE(dti4D->volumeOnsetTime[v], dti4D->volumeOnsetTime[0]))
							isSameOnset = false;
						if (!isSameFloatGE(dti4D->frameReferenceTime[v], dti4D->frameReferenceTime[0]))
							isFrtVaries = true;
					}
					if (isSameOnset && isFrtVaries) {
						if (dcmList[indx0].manufacturer == kMANUFACTURER_GE) {
							for (int v = 0; v < nTR; v++)
								dti4D->volumeOnsetTime[v] = dti4D->frameReferenceTime[v] / 1000.0;
							printWarning("PET frames share one AcquisitionTime: FrameTimesStart taken from FrameReferenceTime (0054,1300), which GE writes as frame start\n");
						} else {
							dti4D->volumeOnsetTime[0] = -1.0;
							printWarning("PET frames share one AcquisitionTime: FrameTimesStart omitted (FrameReferenceTime convention is vendor specific)\n");
						}
					}
				}
				bool trVaries = false;
				bool dayVaries = false;
				float tr = -1.0;
				float mintr = 1000000;
				float maxtr = -1.0;
				float volumeTimeStartFirstStartLast = -1.0;
				int nVol = 0;
				uint64_t prevVolIndx = indx0;
				for (int i = 0; i < nConvert; i++)
					if (isSamePosition(dcmList[indx0], dcmList[dcmSort[i].indx])) {
						float trDiff = acquisitionTimeDifference(&dcmList[prevVolIndx], &dcmList[dcmSort[i].indx]);
						prevVolIndx = dcmSort[i].indx;
						nVol++;
						if (trDiff <= 0)
							continue;
						mintr = min(mintr, trDiff);
						maxtr = max(maxtr, trDiff);
						if (tr < 0)
							tr = trDiff;
						if (trDiff < 0)
							dayVaries = true;
						float trDiff0 = acquisitionTimeDifference(&dcmList[indx0], &dcmList[dcmSort[i].indx]);
						volumeTimeStartFirstStartLast = max(volumeTimeStartFirstStartLast, trDiff0);
					}
				float toleranceSec = 50.0 / 1000.0; // e.g. 50/1000 = 50ms
				if ((nVol > 1) && (volumeTimeStartFirstStartLast > 0.0)) {
					tr = volumeTimeStartFirstStartLast / (nVol - 1.0);
					if (fabs(tr - hdr0.pixdim[4]) > toleranceSec) {
						if (dcmList[indx0].numberOfAverages > 1.0) // e.g. Mediso will save averaged data
							tr = tr / dcmList[indx0].numberOfAverages;
						if (fabs(tr - hdr0.pixdim[4]) > toleranceSec) {
							if (hdr0.pixdim[4] > 0.0)
								printWarning("Discrepancy between reported (%gs) and estimated (%gs) repetition time (issue 560).\n", hdr0.pixdim[4], tr);
							if ((dcmList[indx0].isIR) && (dcmList[indx0].manufacturer != kMANUFACTURER_PHILIPS))
								dti4D->repetitionTimeInversion = hdr0.pixdim[4];
							else
								dti4D->repetitionTimeExcitation = hdr0.pixdim[4];
							hdr0.pixdim[4] = tr;
							dcmList[indx0].TR = tr * 1000.0; // as msec
						}
					}
				}
				if (dcmList[indx0].aslFlags != kASL_FLAG_NONE) { // issue533
					int nTR = 0;
					for (int i = 0; i < nConvert; i++) {
						if (isSamePosition(dcmList[indx0], dcmList[dcmSort[i].indx])) {
							dti4D->triggerDelayTime[nTR] = dcmList[dcmSort[i].indx].triggerDelayTime;
							nTR += 1;
							if (nTR >= kMaxDTI4D)
								break;
						}
					} // for each volume
				} // if ASL
				if ((maxtr - mintr) > toleranceSec)
					trVaries = true;
				if (trVaries) {
					if (dayVaries)
						printWarning("Seconds between volumes varies (perhaps run through midnight)\n");
					else
						printWarning("Seconds between volumes varies\n");
					// issue 407: fall back to inter-volume acquisitionTime deltas when SeriesTime unavailable
					if (seriesSec < 0) {
						int nTR = 0;
						for (int i = 0; i < nConvert; i++)
							if (isSamePosition(dcmList[indx0], dcmList[dcmSort[i].indx])) {
								float trDiff = acquisitionTimeDifference(&dcmList[indx0], &dcmList[dcmSort[i].indx]);
								dti4D->volumeOnsetTime[nTR] = trDiff;
								dti4D->decayFactor[nTR] = dcmList[dcmSort[i].indx].decayFactor;
								nTR += 1;
								if (nTR >= kMaxDTI4D)
									break;
							}
					}
					if (dcmList[indx0].modality != kMODALITY_PT)
						dti4D->decayFactor[0] = -1.0; // only for PET
					else
						hdr0.pixdim[4] = 0.0;
					// saveAs3D = true;
					// printWarning("Creating independent volumes as time between volumes varies\n");
					if (opts.isVerbose) {
						printMessage(" OnsetTime = [");
						for (int i = 0; i < nConvert; i++)
							if (isSamePosition(dcmList[indx0], dcmList[dcmSort[i].indx])) {
								float trDiff = acquisitionTimeDifference(&dcmList[indx0], &dcmList[dcmSort[i].indx]);
								printMessage(" %g", trDiff);
							}
						printMessage(" ]\n");
					}
				} // if trVaries
			} // if PET
			// next: detect variable inter-slice distance
			float dx = intersliceDistance(dcmList[dcmSort[0].indx], dcmList[dcmSort[1].indx]);
			// #ifdef myInstanceNumberOrderIsNotSpatial
			if (!isSameFloat(dx, 0.0)) // only for XYZT, not TXYZ: perhaps run for swapDim3Dim4? Extremely rare anomaly
				if (!ensureSequentialSlicePositions(hdr0.dim[3], hdr0.dim[4], dcmSort, dcmList, opts.isVerbose))
					dx = intersliceDistance(dcmList[dcmSort[0].indx], dcmList[dcmSort[1].indx]);
			indx0 = dcmSort[0].indx;
			// #endif
			bool dxVaries = false;
			for (int i = 1; i < nConvert; i++)
				if (!isSameFloatT(dx, intersliceDistance(dcmList[dcmSort[i - 1].indx], dcmList[dcmSort[i].indx]), kSliceTolerance))
					dxVaries = true;
			if (hdr0.dim[4] < 2) {
				if (dxVaries) {
					sliceMMarray = (float *)malloc(sizeof(float) * nConvert);
					sliceMMarray[0] = 0.0f;
					for (int i = 1; i < nConvert; i++)
						sliceMMarray[i] = intersliceDistance(dcmList[dcmSort[0].indx], dcmList[dcmSort[i].indx]);
					printWarning("Interslice distance varies in this volume (incompatible with NIfTI format).\n");
					if (opts.isVerbose) {
						printMessage("Dimensions %d %d %d %d nAcq %d nConvert %d\n", hdr0.dim[1], hdr0.dim[2], hdr0.dim[3], hdr0.dim[4], nAcq, nConvert);
						printMessage(" Distance from first slice:\n");
						printMessage("dx=[0");
						for (int i = 1; i < nConvert; i++)
							printMessage(" %g", sliceMMarray[i]);
						printMessage("]\n");
					}
#ifndef myInstanceNumberOrderIsNotSpatial
					// kludge to handle single volume without instance numbers (0020,0013), e.g. https://www.morphosource.org/Detail/MediaDetail/Show/media_id/8430
					bool isInconsistentSliceDir = false;
					int slicePositionRepeats = 1; // how many times is first position repeated
					if (nConvert > 2) {
						float dxPrev = intersliceDistance(dcmList[dcmSort[0].indx], dcmList[dcmSort[1].indx]);
						if (isSameFloatGE(dxPrev, 0.0))
							slicePositionRepeats++;
						for (int i = 2; i < nConvert; i++) {
							float dx = intersliceDistance(dcmList[dcmSort[0].indx], dcmList[dcmSort[i].indx]);
							if (dx < dxPrev)
								isInconsistentSliceDir = true;
							if (isSameFloatGE(dxPrev, 0.0))
								slicePositionRepeats++;
							dxPrev = dx;
						}
					}
					if ((isInconsistentSliceDir) && (slicePositionRepeats == 1)) {
						// printWarning("Slice order as defined by instance number not spatially sequential.\n");
						// printWarning("Attempting to reorder slices based on spatial position.\n");
						ensureSequentialSlicePositions(hdr0.dim[3], hdr0.dim[4], dcmSort, dcmList, opts.isVerbose);
						dx = intersliceDistance(dcmList[dcmSort[0].indx], dcmList[dcmSort[1].indx]);
						hdr0.pixdim[3] = dx;
						isInconsistentSliceDir = false;
						// code below duplicates prior code, could be written as modular function(s)
						indx0 = dcmSort[0].indx;
						// if (nConvert > 1)
						//	indx1 = dcmSort[1].indx;
						dxVaries = false;
						dx = intersliceDistance(dcmList[dcmSort[0].indx], dcmList[dcmSort[1].indx]);
						for (int i = 1; i < nConvert; i++)
							if (!isSameFloatT(dx, intersliceDistance(dcmList[dcmSort[i - 1].indx], dcmList[dcmSort[i].indx]), kSliceTolerance))
								dxVaries = true;
						for (int i = 1; i < nConvert; i++)
							sliceMMarray[i] = intersliceDistance(dcmList[dcmSort[0].indx], dcmList[dcmSort[i].indx]);
						// printf("dx=[");
						// for (int i = 1; i < nConvert; i++)
						//	printf("%g ", intersliceDistance(dcmList[dcmSort[0].indx],dcmList[dcmSort[i].indx]) );
						// printf("\n");
						isInconsistentSliceDir = false;
						slicePositionRepeats = 1; // recount after reordering (was a shadowing declaration, so the message below reported the stale count)
						if (nConvert > 2) {
							float dxPrev = intersliceDistance(dcmList[dcmSort[0].indx], dcmList[dcmSort[1].indx]);
							if (isSameFloatGE(dxPrev, 0.0))
								slicePositionRepeats++;
							for (int i = 2; i < nConvert; i++) {
								float dx = intersliceDistance(dcmList[dcmSort[0].indx], dcmList[dcmSort[i].indx]);
								if (dx < dxPrev)
									isInconsistentSliceDir = true;
								if (isSameFloatGE(dxPrev, 0.0))
									slicePositionRepeats++;
								dxPrev = dx;
							}
						}
						if (!dxVaries) {
							printMessage("Slice re-ordering resolved inter-slice distance variability.\n");
							free(sliceMMarray);
							sliceMMarray = NULL;
						}
					}
					if (isInconsistentSliceDir) {
						printMessage("Unable to equalize slice distances: slice order not consistently ascending.\n");
						printMessage("First spatial position repeated %d times\n", slicePositionRepeats);
						printError(" Recompiling with '-DmyInstanceNumberOrderIsNotSpatial' might help.\n");
						return EXIT_FAILURE;
					}
#endif
					int imageNumRange = 1 + abs(dcmList[dcmSort[nConvert - 1].indx].imageNum - dcmList[dcmSort[0].indx].imageNum);
					if ((imageNumRange > 1) && (imageNumRange != nConvert)) {
						if ((dcmList[dcmSort[0].indx].locationsInAcquisition > 0) && ((nConvert % dcmList[dcmSort[0].indx].locationsInAcquisition) != 0))
							printError("Missing images. Found %d images, expected %d slices per volume and instance number (0020,0013) ranges from %d to %d\n", nConvert, dcmList[dcmSort[0].indx].locationsInAcquisition, dcmList[dcmSort[0].indx].imageNum, dcmList[dcmSort[nConvert - 1].indx].imageNum);
						else
							printWarning("Missing images? Expected %d images, but instance number (0020,0013) ranges from %d to %d\n", nConvert, dcmList[dcmSort[0].indx].imageNum, dcmList[dcmSort[nConvert - 1].indx].imageNum);
						if (opts.isVerbose) {
							printMessage("instance=[");
							for (int i = 0; i < nConvert; i++) {
								printMessage(" %d", dcmList[dcmSort[i].indx].imageNum);
							}
							printMessage("]\n");
						}
					} // imageNum not sequential
				} // dx varies
			} // not 4D
			if ((hdr0.dim[4] > 0) && (dxVaries) && (dx == 0.0) && (usesGenericGeometry(dcmList[dcmSort[0].indx].manufacturer) || (dcmList[dcmSort[0].indx].manufacturer == kMANUFACTURER_GE) || (dcmList[dcmSort[0].indx].manufacturer == kMANUFACTURER_PHILIPS))) { // Niels Janssen has provided GE sequential multi-phase acquisitions that also require swizzling
				swapDim3Dim4(hdr0.dim[3], hdr0.dim[4], dcmSort);
				dx = intersliceDistance(dcmList[dcmSort[0].indx], dcmList[dcmSort[1].indx]);
				if (opts.isVerbose)
					printMessage("Swizzling 3rd and 4th dimensions (XYTZ -> XYZT), assuming interslice distance is %f\n", dx);
			}
			if ((dx == 0.0) && (!dxVaries)) { // all images are the same slice - 16 Dec 2014
				printWarning("All images appear to be a single slice - please check slice/vector orientation\n");
				hdr0.dim[3] = 1;
				hdr0.dim[4] = nConvert;
				hdr0.dim[0] = 4;
			}
			if ((dx > 0) && (!isSameFloatGE(dx, hdr0.pixdim[3])))
				hdr0.pixdim[3] = dx;
			dcmList[dcmSort[0].indx].xyzMM[3] = dx; // 16Sept2014 : correct DICOM for true distance between slice centers:
													// e.g. MCBI Siemens ToF 0018:0088 reports 16mm SpacingBetweenSlices, but actually 0.5mm
		} else if (hdr0.dim[4] < 2) {
			hdr0.dim[4] = nConvert;
			hdr0.dim[0] = 4;
		} else {
			hdr0.dim[5] = nConvert;
			hdr0.dim[0] = 5;
		}
		if (((dcmList[indx0].manufacturer == kMANUFACTURER_TOSHIBA) || (dcmList[indx0].manufacturer == kMANUFACTURER_CANON)) && (dcmList[indx0].CSA.numDti < 1) && (nConvert > 1) && (hdr0.dim[4] > 1)) {
			// TOSHIBA omits 0018,9087 from B=0 volumes in diffusion series. Since most diffusion series start with B=0 volume, this would cause us to detect a diffusion series
			for (int i = 1; i < nConvert; i++)
				if (dcmList[dcmSort[i].indx].CSA.numDti > 0)
					dcmList[indx0].CSA.numDti = 1;
		}
		// printMessage(" %d %d %d %d %lu\n", hdr0.dim[1], hdr0.dim[2], hdr0.dim[3], hdr0.dim[4], (unsigned long)[imgM length]);
		struct nifti_1_header hdrI;
		// double time = -1.0;
		if ((!opts.isOnlyBIDS) && (nConvert > 1)) {
			// for (int i = 0; i < nConvert; i++)
			//	printMessage("%d\t%s\n", i, nameList->str[indx]);
			// int iStart = 1;
			// if (isReorder) iStart = 0;
			// for (int i = 1; i < nConvert; i++) { //<- works except where ensureSequentialSlicePositions() changes 1st slice
			for (int i = 0; i < nConvert; i++) { // stack additional images
				indx = dcmSort[i].indx;
				// double time2 = dcmList[dcmSort[i].indx].acquisitionTime;
				// if (time != time2)
				//	printWarning("%g\n", time2);
				// time = time2;
				// if (headerDcm2Nii(dcmList[indx], &hdrI) == EXIT_FAILURE) return EXIT_FAILURE;
				img = nii_loadImgXL(nameList->str[indx], &hdrI, dcmList[indx], iVaries, opts.compressFlag, opts.isVerbose, dti4D);
				if (img == NULL)
					return EXIT_FAILURE;
				if ((hdr0.dim[1] != hdrI.dim[1]) || (hdr0.dim[2] != hdrI.dim[2]) || (hdr0.bitpix != hdrI.bitpix)) {
					printError("Image dimensions differ %s %s", nameList->str[dcmSort[0].indx], nameList->str[indx]);
					free(imgM);
					free(img);
					return EXIT_FAILURE;
				}
				memcpy(&imgM[(uint64_t)i * imgsz], &img[0], imgsz);
				free(img);

#ifdef USING_DCM2NIIXFSWRAPPER
				/* At the MGH Martinos scanners, AutoScale functor scales data before saving them to DICOM.
				 * The scale factor is saved in DICOM tag (0020, 4000). Dcm2niix retrieves (0020, 4000) as image comments,
				 * and saves it in nifti header field aux_file. The string format is `Scale Factor: %f`.
				 *
				 * Save the scale factors for each slice.
				 * Freesurfer mri_convert uses the scale factors to undo the scaling applied by AutoScale functor.
				 */
				const char *AutoScale_Key = "Scale Factor:";
				float ascale_factor = 1.0;
				if (strncmp(hdrI.aux_file, AutoScale_Key, strlen(AutoScale_Key)) == 0) {
					ascale_factor = (float)strtod(&(hdrI.aux_file[strlen(AutoScale_Key) + 1]), NULL);
					ascalefactors.push_back(ascale_factor);
				}
				if (opts.isVerbose)
					printMessage("(verbose) load Image #%d %s (autoscale factor: %f)\n", i, nameList->str[indx], ascale_factor);
#endif
			}
		} // skip if we are only creating BIDS
		if (hdr0.dim[4] > 1) // for 4d datasets, last volume should be acquired before first
			checkDateTimeOrder(&dcmList[dcmSort[0].indx], &dcmList[dcmSort[nConvert - 1].indx]);
	}
	bool ok = setBids(&dcmList[indx0], nameList->str[dcmSort[0].indx], nConvert, opts.isVerbose);
	if (opts.isIgnoreDerivedAnd2D && !ok) {
		if (opts.isVerbose > 1)
			printMessage("Ignoring derived image(s) of series %ld %s\n", dcmList[indx].seriesNum, nameList->str[indx]);
		return EXIT_SUCCESS;
	}
	int sliceDir = sliceTimingCore(dcmSort, dcmList, &hdr0, opts.isVerbose, nameList->str[dcmSort[0].indx], nConvert, opts);
#ifdef myReportSliceFilenames
	if (sliceDir < 0) {
		for (int i = nConvert; i > 0; --i)
			printMessage("|%d|%s\n", i, nameList->str[dcmSort[i - 1].indx]);
	} else {
		for (int i = 0; i < nConvert; i++)
			printMessage("|%d|%s\n", i, nameList->str[dcmSort[i].indx]);
	}
#endif
	if (strlen(dcmList[dcmSort[0].indx].protocolName) < 1) // beware: tProtocolName can vary within a series "t1+AF8-mpr+AF8-ns+AF8-sag+AF8-p2+AF8-iso" vs "T1_mprage_ns_sag_p2_iso 1.0mm_192"
		rescueProtocolName(&dcmList[dcmSort[0].indx], nameList->str[dcmSort[0].indx]);
	// move before headerDcm2Nii2 checkSliceTiming(&dcmList[indx0], &dcmList[indx1]);
	char pathoutname[2048] = {""};
	if (nii_createFilename(dcmList[dcmSort[0].indx], pathoutname, opts) == EXIT_FAILURE) { // make sure call is subsequent to rescueProtocolName()
		free(imgM);
		return EXIT_FAILURE;
	}
	if (strlen(pathoutname) < 1) {
		free(imgM);
		return EXIT_FAILURE;
	}

#ifndef USING_DCM2NIIXFSWRAPPER
	// skip converting if user has specified one or more series, but has not specified this one
	if (opts.numSeries > 0) { // issue453: moved to before saveBIDS
		int i = 0;
		double seriesNum = (double)dcmList[dcmSort[0].indx].seriesUidCrc;
		int segVolEcho = segVol;
		if ((dcmList[dcmSort[0].indx].echoNum > 1) && (segVolEcho <= 0))
			segVolEcho = dcmList[dcmSort[0].indx].echoNum + 1;
		if (segVolEcho > 0)
			seriesNum = seriesNum + ((double)segVolEcho - 1.0) / 10.0;
		for (; i < opts.numSeries; i++) {
			if (isSameDouble(opts.seriesNumber[i], seriesNum))
				break;
		}
		if (i == opts.numSeries)
			return EXIT_SUCCESS;
	}
#else
	// opts.numSeries equals to 1
	double seriesNum = (double)dcmList[dcmSort[0].indx].seriesUidCrc;
	if (!isSameDouble(opts.seriesNumber[0], seriesNum))
		return EXIT_SUCCESS;
#endif

	// issue 1024: Siemens 3D EPI (WIP "vx_ep3d") reports the per-shot TR in
	// (0018,0080), but BIDS RepetitionTime must be the volume-to-volume time.
	// These enhanced multiframe series (one 3D volume per file) bypass the
	// classic issue-560 estimator, which only runs in the dim[3]<2 stacking
	// path. Prefer the measured inter-volume AcquisitionDateTime spacing
	// (robust, vendor-neutral, cf. Philips issue369); fall back to the
	// shot-TR x partitions / 3D-acceleration formula (which assumes a single
	// multi-echo shot, a factor DICOM does not encode) when timestamps are
	// unavailable. The per-shot TR is preserved as RepetitionTimeExcitation.
	{
		uint64_t tIdx = dcmSort[0].indx;
		// Skip the volume-TR override for ASL (perf): multi-PLD ASL volumes are
		// unevenly spaced by design (each PLD has different timing), so there is no
		// single volume TR — the per-shot RepetitionTime is correct and the
		// per-volume timing is carried by PostLabelingDelay. setBids() above set
		// bidsDataType from the (non-renameable) CSA sequence name, so this excludes
		// tgse_pcasl/ep2d_pcasl etc. without touching 3D-EPI fMRI (bidsDataType func).
		bool isPerfusionAsl = (strcmp(dcmList[tIdx].CSA.bidsDataType, "perf") == 0);
		if ((dcmList[tIdx].is3DAcq) && (hdr0.dim[4] > 1) && (dcmList[tIdx].TR > 0.0) && (!isPerfusionAsl)) {
			int nVol = 0;
			float span = -1.0;
			for (int i = 0; i < nConvert; i++)
				if (isSamePosition(dcmList[tIdx], dcmList[dcmSort[i].indx])) {
					nVol++;
					span = max(span, (float)acquisitionTimeDifference(&dcmList[tIdx], &dcmList[dcmSort[i].indx]));
				}
			float volTRsec = -1.0;
			if ((nVol > 1) && (span > 0.0)) // primary: measured volume-to-volume spacing
				volTRsec = span / (nVol - 1.0);
			else if ((dcmList[tIdx].bandwidthPerPixelPhaseEncode > 0.0) && (dcmList[tIdx].phaseEncodingStepsOutOfPlane > 0) && (dcmList[tIdx].accelFactOOP >= 1.0)) // fallback: parameter formula
				// per-shot TR x partitions / 3D-accel x concatenations (multi-echo shots, issue 1024)
				volTRsec = (dcmList[tIdx].TR * dcmList[tIdx].phaseEncodingStepsOutOfPlane / dcmList[tIdx].accelFactOOP * dcmList[tIdx].numberOfConcatenations) / 1000.0;
			float reportedTRsec = dcmList[tIdx].TR / 1000.0;
			if ((volTRsec > 0.0) && ((volTRsec - reportedTRsec) > 0.050)) { // only when volume TR exceeds the reported per-shot TR
				printMessage("3D EPI: RepetitionTime set to volume TR %.4gs (per-shot TR %.4gs, RepetitionTimeExcitation) [issue 1024]\n", volTRsec, reportedTRsec);
				dti4D->repetitionTimeExcitation = reportedTRsec;
				dcmList[tIdx].TR = volTRsec * 1000.0;
				hdr0.pixdim[4] = volTRsec;
			}
		}
	}
	char bidsPathoutname[2048] = {""};
	strcpy(bidsPathoutname, pathoutname);
	bool isBIDSSidecar = (opts.numSeries >= 0) && opts.isCreateBIDS;
	int bidsStatus = EXIT_SUCCESS;
	// Unequal slice spacing (one classic 3D stack): each NIfTI slice's distance
	// along the bed (ImagePositionPatient) from NIfTI slice 0, reversed and rebased
	// when nii_flipZ will reverse the slices. Written to the sidecar
	// (SlicePositions) and used for the raw image's slice step; the _Eq/_Tilt
	// resampling keeps its own inputs (sliceMMarray, pixdim).
	// 3D acquisitions are rotated to an orthogonal grid (nii_setOrtho, below) when their
	// slices are equidistant within 10% (issue539); then dim 3 is no longer the slice axis.
	// (The rotate test is repeated there: an Enhanced file's dims are not final here.)
	bool isRotate3D = (opts.isRotate3DAcq) && (dcmList[dcmSort[0].indx].is3DAcq) && (!dcmList[dcmSort[0].indx].isEPI) && (hdr0.dim[3] > 1) && (hdr0.dim[0] < 4);
	bool isSliceEquidistant = true;
	float unequalGap[2] = {0.0f, 0.0f}; // the first pair breaking the 10% test, for the warning
	if ((nConvert > 2) && (sliceMMarray != NULL)) {
		float dx = sliceMMarray[1] - sliceMMarray[0];
		float thr = fabs(dx) * 0.1;
		for (int i = 2; i < nConvert; i++)
			if (fabs(dx - (sliceMMarray[i] - sliceMMarray[i - 1])) > (thr)) {
				unequalGap[0] = dx;
				unequalGap[1] = sliceMMarray[i] - sliceMMarray[i - 1];
				isSliceEquidistant = false;
				break;
			}
	}
	float *slicePos = NULL;
	int nSlicePos = 0;
	if ((sliceMMarray != NULL) && !(isRotate3D && isSliceEquidistant) && (hdr0.dim[4] < 2) && (nConvert == hdr0.dim[3]) && (!isNanPosition(dcmList[dcmSort[0].indx]))) {
		int n = hdr0.dim[3];
		slicePos = (float *)malloc(n * sizeof(float));
		if (slicePos == NULL) {
			printError("Unable to allocate slice positions\n");
			free(sliceMMarray);
#ifndef USING_DCM2NIIXFSWRAPPER
			free(imgM);
#endif
			return EXIT_FAILURE;
		}
		nSlicePos = n;
#ifndef USING_DCM2NIIXFSWRAPPER
		bool isRev = sliceDir < 0; // nii_flipZ below reverses the slices
#else
		bool isRev = false;
#endif
		float *p0 = dcmList[dcmSort[isRev ? n - 1 : 0].indx].patientPosition;
		for (int k = 0; k < n; k++) {
			float *pk = dcmList[dcmSort[isRev ? n - 1 - k : k].indx].patientPosition;
			slicePos[k] = vec3Length(setVec3(pk[1] - p0[1], pk[2] - p0[2], pk[3] - p0[3]));
		}
		for (int k = 0; k < n; k++)
			if (isnan(slicePos[k])) { // a slice without ImagePositionPatient: no positions
				nSlicePos = 0;
				break;
			}
	}
	if (opts.numSeries >= 0) // issue453
		bidsStatus = nii_SaveBIDSX(bidsPathoutname, dcmList[dcmSort[0].indx], opts, &hdr0, nameList->str[dcmSort[0].indx], dti4D, NULL, slicePos, nSlicePos);
	if (opts.isOnlyBIDS) {
		free(slicePos);
		if (isBIDSSidecar && (bidsStatus == EXIT_SUCCESS))
			reproinAppendProvenance(bidsPathoutname, dcmList[dcmSort[0].indx], opts);
		// note we waste time loading every image, however this ensures hdr0 matches actual output
#ifndef USING_DCM2NIIXFSWRAPPER
		free(imgM);
#endif
		return bidsStatus;
	}
	if (bidsStatus != EXIT_SUCCESS) {
		free(slicePos);
#ifndef USING_DCM2NIIXFSWRAPPER
		free(imgM);
#endif
		return EXIT_FAILURE;
	}
	if ((segVol >= 0) && (hdr0.dim[4] > 1)) {
		int inVol = hdr0.dim[4];
		int nVol = 0;
		for (int v = 0; v < inVol; v++)
			if (dti4D->gradDynVol[v] == segVol)
				nVol++;
		if (nVol < 1) {
			printError("Series %d does not exist\n", segVol);
			removeBIDSSidecar(bidsPathoutname);
			free(slicePos);
			return EXIT_FAILURE;
		}
		size_t imgsz4D = imgsz;
		if (nVol < 2)
			hdr0.dim[0] = 3; // 3D
		hdr0.dim[4] = 1;
		size_t imgsz3D = nii_ImgBytes(hdr0);
		unsigned char *img4D = (unsigned char *)malloc(imgsz4D);
		memcpy(&img4D[0], &imgM[0], imgsz4D);
		free(imgM);
		imgM = (unsigned char *)malloc(imgsz3D * nVol);
		int outVol = 0;
		for (int v = 0; v < inVol; v++) {
			if ((dti4D->gradDynVol[v] == segVol) && (outVol < nVol)) {
				memcpy(&imgM[outVol * imgsz3D], &img4D[v * imgsz3D], imgsz3D);
				outVol++;
			}
		}
		hdr0.dim[4] = nVol;
		imgsz = nii_ImgBytes(hdr0);
		free(img4D);
		saveAs3D = false;
	}
	// Prevent these DICOM files from being reused.
	for (int i = 0; i < nConvert; ++i)
		dcmList[dcmSort[i].indx].converted2NII = 1;
	if (opts.numSeries < 0) { // report series number but do not convert
		free(slicePos);
		int segVolEcho = segVol;
		if ((dcmList[dcmSort[0].indx].echoNum > 1) && (segVolEcho <= 0))
			segVolEcho = dcmList[dcmSort[0].indx].echoNum + 1;
		if (segVolEcho >= 0) {
			printMessage("\t%u.%d\t%s\n", dcmList[dcmSort[0].indx].seriesUidCrc, segVolEcho - 1, pathoutname);
			// printMessage("\t%ld.%d\t%s\n", dcmList[dcmSort[0].indx].seriesNum, segVol-1, pathoutname);
		} else {
			printMessage("\t%u\t%s\n", dcmList[dcmSort[0].indx].seriesUidCrc, pathoutname);
			// printMessage("\t%ld\t%s\n", dcmList[dcmSort[0].indx].seriesNum, pathoutname);
		}
		printMessage(" %s\n", nameList->str[dcmSort[0].indx]);
		return EXIT_SUCCESS;
	}
	struct nifti_1_header hdrrx = hdr0;
	bool isFlipZ = false;
	if (sliceDir < 0) {
#ifdef USING_DCM2NIIXFSWRAPPER // freesurfer fix dcm/261000-10-6?.dcm
		printMessage("***USING_DCM2NIIXFSWRAPPER***: skip nii_flipZ() when sliceDir < 0 (%s:%s:%d)\n", __FILE__, __func__, __LINE__);
#else
		isFlipZ = true;
		imgM = nii_flipZ(imgM, &hdr0);
		sliceDir = abs(sliceDir); // change this, we have flipped the image so GE DTI bvecs no longer need to be flipped!
#endif
	}
	nii_saveText(pathoutname, dcmList[dcmSort[0].indx], opts, &hdr0, nameList->str[indx]);
	int numADC = 0;
	int *volOrderIndex = nii_saveDTI(pathoutname, nConvert, dcmSort, dcmList, opts, sliceDir, dti4D, &numADC, hdr0.dim[4]);
	PhilipsPrecise(&dcmList[dcmSort[0].indx], opts.isPhilipsFloatNotDisplayScaling, &hdr0, opts.isVerbose);
	if ((dcmList[dcmSort[0].indx].bitsStored == 12) && (dcmList[dcmSort[0].indx].bitsAllocated == 16))
		nii_mask12bit(imgM, &hdr0, dcmList[dcmSort[0].indx].isSigned);
	if ((opts.saveFormat == kSaveFormatMGH) && (hdr0.datatype == DT_UINT16))
		imgM = nii_uint16toFloat32(imgM, &hdr0, opts.isVerbose);
	if ((opts.isMaximize16BitRange == kMaximize16BitRange_True) && (hdr0.datatype == DT_INT16)) {
		nii_scale16bitSigned(imgM, &hdr0, opts.isVerbose); // allow INT16 to use full dynamic range
	} else if ((opts.isMaximize16BitRange == kMaximize16BitRange_True) && (hdr0.datatype == DT_UINT16) && (!dcmList[dcmSort[0].indx].isSigned)) {
		nii_scale16bitUnsigned(imgM, &hdr0, opts.isVerbose); // allow UINT16 to use full dynamic range
	} else if ((opts.isMaximize16BitRange == kMaximize16BitRange_False) && (hdr0.datatype == DT_UINT16) && (!dcmList[dcmSort[0].indx].isSigned))
		nii_check16bitUnsigned(imgM, &hdr0, opts.isVerbose); // save UINT16 as INT16 if we can do this losslessly
	if ((dcmList[dcmSort[0].indx].isXA10A) && (nConvert > 1) && (nConvert == (hdr0.dim[3] * hdr0.dim[4])))
		printWarning("Siemens XA exported as classic not enhanced DICOM (issue 236)\n");
#ifndef USING_DCM2NIIXFSWRAPPER
	printMessage("Convert %d DICOM as %s (%dx%dx%dx%d)\n", nConvert, pathoutname, hdr0.dim[1], hdr0.dim[2], hdr0.dim[3], hdr0.dim[4]);
#else
	printMessage("Convert %d DICOM (%dx%dx%dx%d)\n", nConvert, hdr0.dim[1], hdr0.dim[2], hdr0.dim[3], hdr0.dim[4]);
#endif
#ifndef USING_R
	fflush(stdout); // show immediately if run from MRIcroGL GUI
#endif
		//~ if (!dcmList[dcmSort[0].indx].isSlicesSpatiallySequentialPhilips)
	//~ 	nii_reorderSlices(imgM, &hdr0, dti4D);
	// hdr0.pixdim[3] = dxNoTilt;
	if ((hdr0.dim[3] < 2) && (!isnan(dcmList[dcmSort[0].indx].patientPosition[0])))
		printWarning("Check that 2D images are not mirrored.\n"); // isnan does not warn for non-spatial images (physio)
#ifndef USING_R
	else
		fflush(stdout); // GUI buffers printf, display all results
#endif
	// 3D-EPI vs 3D SPACE/MPRAGE/ETC
	bool isFlipY = false;
	bool isSetOrtho = false;
	if ((opts.isRotate3DAcq) && (dcmList[dcmSort[0].indx].is3DAcq) && (!dcmList[dcmSort[0].indx].isEPI) && (hdr0.dim[3] > 1) && (hdr0.dim[0] < 4)) {
		if (isSliceEquidistant) { // issue539
			imgM = nii_setOrtho(imgM, &hdr0);
			isSetOrtho = true;
		} else
			printWarning("Unable to rotate 3D volume: slices not equidistant: %g != %g\n", unequalGap[0], unequalGap[1]);
	} else if (opts.isFlipY) { //(FLIP_Y) //(dcmList[indx0].CSA.mosaicSlices < 2) &&
		imgM = nii_flipY(imgM, &hdr0);
		isFlipY = true;
	} else
		printMessage("DICOM row order preserved: may appear upside down in tools that ignore spatial transforms\n");
	if ((dcmList[dcmSort[0].indx].epiVersionGE == kGE_EPI_PEPOLAR_REV) || (dcmList[dcmSort[0].indx].epiVersionGE == kGE_EPI_PEPOLAR_FWD_REV_FLIP) || (dcmList[dcmSort[0].indx].epiVersionGE == kGE_EPI_PEPOLAR_REV_FWD_FLIP)) {
		imgM = nii_flipImgY(imgM, &hdr0);
	}
	// begin: gantry tilt we need to save the shear in the transform
	mat44 sForm;
	LOAD_MAT44(sForm,
			   hdr0.srow_x[0], hdr0.srow_x[1], hdr0.srow_x[2], hdr0.srow_x[3],
			   hdr0.srow_y[0], hdr0.srow_y[1], hdr0.srow_y[2], hdr0.srow_y[3],
			   hdr0.srow_z[0], hdr0.srow_z[1], hdr0.srow_z[2], hdr0.srow_z[3]);
	// Raw image geometry (gantry tilt, unequal slice spacing): the slice step and,
	// with tilt, the bed direction come from ImagePositionPatient; restored after the
	// raw save so _Tilt/_Eq keep their inputs.
	bool isRawGeometry = false;
	float rawSrow[3][4];
	memcpy(rawSrow[0], hdr0.srow_x, sizeof(rawSrow[0]));
	memcpy(rawSrow[1], hdr0.srow_y, sizeof(rawSrow[1]));
	memcpy(rawSrow[2], hdr0.srow_z, sizeof(rawSrow[2]));
	// pixdim and qform, also restored after the raw save
	float rawPixdim[8], rawQform[6] = {hdr0.quatern_b, hdr0.quatern_c, hdr0.quatern_d, hdr0.qoffset_x, hdr0.qoffset_y, hdr0.qoffset_z};
	memcpy(rawPixdim, hdr0.pixdim, sizeof(rawPixdim));
	// First to last slice in DICOM order (RAS mm): one Enhanced file's frames or the sorted files.
	float *p1 = dcmList[indx0].patientPosition;
	float *pN = (dcmList[indx0].xyzDim[3] > 1) ? dcmList[indx0].patientPositionLast : dcmList[dcmSort[nConvert - 1].indx].patientPosition;
	vec3 rawSpan = setVec3(p1[1] - pN[1], p1[2] - pN[2], pN[3] - p1[3]);
	// The raw slice step: minimax over the slice positions when spacing varies, else the mean (NaN: no positions).
	float rawStep = (hdr0.dim[3] < 2) ? 0.0f : (nSlicePos == 0) ? vec3Length(rawSpan) / (hdr0.dim[3] - 1) : minimaxSliceStep(slicePos, nSlicePos);
	free(slicePos);
	if (!isSameFloatGE(dcmList[indx0].gantryTilt, 0.0)) {
		float thetaRad = dcmList[indx0].gantryTilt * M_PI / 180.0;
		float c = cos(thetaRad);
		if (!isSameFloatGE(c, 0.0)) {
			// gantry tilt formula changed with issue697
			/*printf("a=[%g %g %g %g; %g %g %g %g; %g %g %g %g; 0 0 0 1];\n",
				hdr0.srow_x[0], hdr0.srow_x[1], hdr0.srow_x[2], hdr0.srow_x[3],
				hdr0.srow_y[0], hdr0.srow_y[1], hdr0.srow_y[2], hdr0.srow_y[3],
				hdr0.srow_z[0], hdr0.srow_z[1], hdr0.srow_z[2], hdr0.srow_z[3]
			);*/
			hdr0.srow_y[2] = 0.0;			 // remove gantry tilt
			// The sheared slice column moves along the bed by the bed step: the
			// ImagePositionPatient distance between adjacent slices, over one Enhanced
			// file's frames or the sorted files (not pixdim[3]: classic slices store the
			// perpendicular spacing, bed step x cos(tilt), an Enhanced file without
			// SpacingBetweenSlices the IPP distance). Unequal spacing: the minimax step.
			// Its sign follows the slice direction.
			float bedStep = rawStep;
			if (!(bedStep > 0.0)) // NaN (no ImagePositionPatient) or a single slice
				bedStep = hdr0.pixdim[3] / c;
			hdr0.srow_z[2] = copysignf(bedStep, sForm.m[2][2]);
			isRawGeometry = true;
											 /*printf("b=[%g %g %g %g; %g %g %g %g; %g %g %g %g; 0 0 0 1];\n",
												 hdr0.srow_x[0], hdr0.srow_x[1], hdr0.srow_x[2], hdr0.srow_x[3],
												 hdr0.srow_y[0], hdr0.srow_y[1], hdr0.srow_y[2], hdr0.srow_y[3],
												 hdr0.srow_z[0], hdr0.srow_z[1], hdr0.srow_z[2], hdr0.srow_z[3]
											 );*/
											 /*
											 LOAD_MAT33(shearMat, 1.0, 0.0, 0.0,
													 0.0, 1.0, sin(thetaRad) / c,
													 0.0, 0.0, 1.0);
											 mat33 s;
											 LOAD_MAT33(s, hdr0.srow_x[0], hdr0.srow_x[1], hdr0.srow_x[2],
													 hdr0.srow_y[0], hdr0.srow_y[1], hdr0.srow_y[2],
													 hdr0.srow_z[0], hdr0.srow_z[1], hdr0.srow_z[2]);
											 s = nifti_mat33_mul(shearMat, s);
											 mat44 shearForm;
											 LOAD_MAT44(shearForm, s.m[0][0], s.m[0][1], s.m[0][2], hdr0.srow_x[3],
													 s.m[1][0], s.m[1][1], s.m[1][2], hdr0.srow_y[3],
													 s.m[2][0], s.m[2][1], s.m[2][2], hdr0.srow_z[3]);
											 setQSForm(&hdr0, shearForm, true);
											 */
		} // avoid div/0: cosine not zero
	} else if ((nSlicePos > 0) && !isSetOrtho) { // unequal spacing without tilt: the slice normal, minimax step
		float len = sqrtf(sForm.m[0][2] * sForm.m[0][2] + sForm.m[1][2] * sForm.m[1][2] + sForm.m[2][2] * sForm.m[2][2]);
		if ((len > 0.0f) && (rawStep > 0.0f)) {
			hdr0.srow_x[2] = sForm.m[0][2] * rawStep / len;
			hdr0.srow_y[2] = sForm.m[1][2] * rawStep / len;
			hdr0.srow_z[2] = sForm.m[2][2] * rawStep / len;
			isRawGeometry = true;
		}
	} // if gantry tilt
	// nii_flipZ put the origin at the last slice along the original column: put it at
	// that slice's ImagePositionPatient (first + span in DICOM order).
	if (isRawGeometry && isFlipZ && !isSetOrtho && !isnan(rawSpan.v[0])) {
		hdr0.srow_x[3] += (hdr0.dim[3] - 1) * rawSrow[0][2] + rawSpan.v[0];
		hdr0.srow_y[3] += (hdr0.dim[3] - 1) * rawSrow[1][2] + rawSpan.v[1];
		hdr0.srow_z[3] += (hdr0.dim[3] - 1) * rawSrow[2][2] + rawSpan.v[2];
	}
	if (isRawGeometry) {
		// pixdim[3] is the raw voxel's thickness, so pixdim x*y*z is its volume:
		// |det| of the sform over the in-plane spacing (with tilt the perpendicular
		// spacing, bed step x cos(tilt); unequal spacing: from the minimax step).
		mat33 m33;
		LOAD_MAT33(m33, hdr0.srow_x[0], hdr0.srow_x[1], hdr0.srow_x[2], hdr0.srow_y[0], hdr0.srow_y[1], hdr0.srow_y[2], hdr0.srow_z[0], hdr0.srow_z[1], hdr0.srow_z[2]);
		float inPlane = hdr0.pixdim[1] * hdr0.pixdim[2];
		if (inPlane > 0.0f)
			hdr0.pixdim[3] = fabsf(nifti_mat33_determ(m33)) / inPlane;
		// Without shear the sform is also a qform: keep the two in agreement.
		if (isSameFloatGE(dcmList[indx0].gantryTilt, 0.0)) {
			mat44 m44;
			LOAD_MAT44(m44, hdr0.srow_x[0], hdr0.srow_x[1], hdr0.srow_x[2], hdr0.srow_x[3], hdr0.srow_y[0], hdr0.srow_y[1], hdr0.srow_y[2], hdr0.srow_y[3], hdr0.srow_z[0], hdr0.srow_z[1], hdr0.srow_z[2], hdr0.srow_z[3]);
			setQSForm(&hdr0, m44, false);
		}
	}
	// end: gantry tilt we need to save the shear in the transform
	int returnCode = EXIT_FAILURE;
#ifndef myNoSave
	// Indicates success or failure of the (last) save
	if (opts.saveFormat != kSaveFormatNIfTI)
		removeSclSlopeInter(&hdr0, imgM);
	if ((opts.saveFormat == kSaveFormatMGH) || (opts.saveFormat == kSaveFormatNRRD))
		imgM = nii_sclToFloat32(imgM, &hdr0, opts.isVerbose);
	// printMessage(" x--> %d ----\n", nConvert);
	if (!opts.isRGBplanar)						  // save RGB as packed RGBRGBRGB... instead of planar RRR..RGGG..GBBB..B
		imgM = nii_planar2rgb(imgM, &hdr0, true); // NIfTI is packed while Analyze was planar
	if ((hdr0.dim[4] > 1) && (saveAs3D))
		returnCode = nii_saveNII3D(pathoutname, hdr0, imgM, opts, dcmList[dcmSort[0].indx]);
	else {
		if (volOrderIndex) // reorder volumes
			imgM = reorderVolumes(&hdr0, imgM, volOrderIndex);
		if ((opts.isIgnoreDerivedAnd2D) && (numADC > 0))
			printMessage("Ignoring derived diffusion image(s). Better isotropic and ADC maps can be generated later processing.\n");
		if ((!opts.isIgnoreDerivedAnd2D) && (numADC > 0)) { // ADC maps can disrupt analysis: save a copy with the ADC map, and another without
			char pathoutnameADC[2048] = {""};
			strcat(pathoutnameADC, pathoutname);
			strcat(pathoutnameADC, "_ADC");
			if (opts.isSave3D)
				nii_saveNII3D(pathoutnameADC, hdr0, imgM, opts, dcmList[dcmSort[0].indx]);
			else
				nii_saveNII(pathoutnameADC, hdr0, imgM, opts, dcmList[dcmSort[0].indx]);
		}
#ifndef myNoRois
		if (isHasOverlay) { // each series can have up to 16 overlays, overlays may not be on all slices
			for (int j = 0; j < kMaxOverlay; j++) {
				bool isOverlay = false;
				for (int i = 0; i < nConvert; i++)
					if (dcmList[dcmSort[i].indx].overlayStart[j] > 0)
						isOverlay = true;
				if (!isOverlay)
					continue;
				char pathoutnameROI[2048] = {""};
				strcat(pathoutnameROI, pathoutname);
				char append[128] = {""};
				snprintf(append, 127, "_ROI%d", j + 1);
				strcat(pathoutnameROI, append);
				struct nifti_1_header hdrr = hdrrx;
				if (hdrr.dim[1] < 1)
					hdrr.dim[1] = 1;
				if (hdrr.dim[2] < 1)
					hdrr.dim[2] = 1;
				if (hdrr.dim[3] < 1)
					hdrr.dim[3] = 1;
				// One ROI volume per image volume: a 4D series stacks its files as the image does.
				int nVol = ((hdrr.dim[4] > 1) && (nConvert == hdrr.dim[3] * hdrr.dim[4])) ? hdrr.dim[4] : 1;
				hdrr.dim[0] = (nVol > 1) ? 4 : 3;
				hdrr.dim[4] = nVol;
				hdrr.bitpix = 8;
				hdrr.datatype = 2;
				hdrr.scl_inter = 0.0;
				hdrr.scl_slope = 1.0;
				int nvox = hdrr.dim[1] * hdrr.dim[2] * hdrr.dim[3] * nVol;
				unsigned char *imgR = (unsigned char *)malloc(nvox);
				for (int v = 0; v < nvox; v++)
					imgR[v] = 0;
				if (nConvert == 1) {
					int indx = dcmSort[0].indx;
					loadOverlay(nameList->str[indx], imgR, dcmList[indx].overlayStart[j], hdrr.dim[1], hdrr.dim[2], hdrr.dim[3]);
				} else if (nConvert == hdrr.dim[3] * nVol) {
					for (int i = 0; i < nConvert; i++) {
						int indx = dcmSort[i].indx;
						if (dcmList[indx].overlayStart[j] > 0) {
							unsigned char *imgRS = imgR + (i * hdrr.dim[1] * hdrr.dim[2]);
							loadOverlay(nameList->str[indx], imgRS, dcmList[indx].overlayStart[j], hdrr.dim[1], hdrr.dim[2], 1);
						} // if overlay on slice
					} // for each volume
				} //
				if (isFlipZ)
					imgR = nii_flipZ(imgR, &hdrr);
				if (isSetOrtho)
					imgR = nii_setOrtho(imgR, &hdrr);
				if (isFlipY)
					imgR = nii_flipY(imgR, &hdrr);
				nii_saveNII(pathoutnameROI, hdrr, imgR, opts, dcmList[dcmSort[0].indx]);
			}
		}
#endif // myNoRois
		imgM = removeADC(&hdr0, imgM, numADC);
		if (bppVaries)
			printMessage("Saving as 32-bit float (bits allocated varies).\n");
		else if (iVaries)
			printMessage("Saving as 32-bit float (slope, intercept or bits allocated varies).\n");
#ifndef USING_R
		// divest does not support non-NIfTI formats, and requires only one
		// image per series, so skip this to avoid double-saving
		if (opts.saveFormat != kSaveFormatNIfTI)
			returnCode = nii_saveForeign(pathoutname, hdr0, imgM, opts, dcmList[dcmSort[0].indx], dti4D, dcmList[indx0].CSA.numDti);
		else if (opts.isSave3D)
			returnCode = nii_saveNII3D(pathoutname, hdr0, imgM, opts, dcmList[dcmSort[0].indx]);
		else
			returnCode = nii_saveNII(pathoutname, hdr0, imgM, opts, dcmList[dcmSort[0].indx]);
#endif
	}
#endif
	if (isRawGeometry) { // _Tilt/_Eq resample from the original transform and spacing
		memcpy(hdr0.srow_x, rawSrow[0], sizeof(rawSrow[0]));
		memcpy(hdr0.srow_y, rawSrow[1], sizeof(rawSrow[1]));
		memcpy(hdr0.srow_z, rawSrow[2], sizeof(rawSrow[2]));
		memcpy(hdr0.pixdim, rawPixdim, sizeof(rawPixdim));
		hdr0.quatern_b = rawQform[0];
		hdr0.quatern_c = rawQform[1];
		hdr0.quatern_d = rawQform[2];
		hdr0.qoffset_x = rawQform[3];
		hdr0.qoffset_y = rawQform[4];
		hdr0.qoffset_z = rawQform[5];
	}
	if ((dcmList[indx0].gantryTilt != 0.0) && (!dcmList[indx0].isUncalibratedTomo)) { // tilt/spacing writers would restore scanner transforms
		setQSForm(&hdr0, sForm, true);
		// if (dcmList[indx0].isResampled) { //we no detect based on image orientation https://github.com/rordenlab/dcm2niix/issues/253
		//  printMessage("Tilt correction skipped: 0008,2111 reports RESAMPLED\n");
		// } else
		if (opts.isTiltCorrect) {
			imgM = nii_saveNII3Dtilt(pathoutname, &hdr0, imgM, opts, dcmList[dcmSort[0].indx], sliceMMarray, dcmList[indx0].gantryTilt, dcmList[indx0].manufacturer);
			strcat(pathoutname, "_Tilt");
		} else
			printMessage("Tilt correction skipped\n");
	}
	// issue 1078: the original image keeps its sidecar when a derived copy (_Eq, _Crop) is not applicable
	int eqCode = kEXIT_NOMINAL;
	int cropCode = kEXIT_NOMINAL;
	if ((sliceMMarray != NULL) && (!isSetOrtho)) {
		if (dcmList[indx0].isResampled) {
			printMessage("Slice thickness correction skipped: 0008,2111 reports RESAMPLED\n");
		} else if (dcmList[indx0].isUncalibratedTomo) {
			printMessage("Slice thickness correction skipped: uncalibrated tomosynthesis\n");
		} else if (!opts.isEquidistantCorrect)
			printMessage("Slice thickness correction skipped\n");
		else
			eqCode = nii_saveNII3Deq(pathoutname, hdr0, imgM, opts, dcmList[dcmSort[0].indx], sliceMMarray);
		free(sliceMMarray);
	}
	// 3D-EPI vs 3D SPACE/MPRAGE/ETC
	if ((opts.isRotate3DAcq) && (opts.isCrop) && (dcmList[indx0].is3DAcq) && (!dcmList[indx0].isEPI) && (hdr0.dim[3] > 1) && (hdr0.dim[0] < 4)) // for T1 scan: && (dcmList[indx0].TE < 25)
		cropCode = nii_saveCrop(pathoutname, hdr0, imgM, opts, dcmList[dcmSort[0].indx]);														// n.b. must be run AFTER nii_setOrtho()!
#ifdef USING_R
	// Note that for R, only one image should be created per series
	// Hence this extra test
	if ((eqCode == EXIT_SUCCESS) || (cropCode == EXIT_SUCCESS))
		returnCode = EXIT_SUCCESS;
	if (returnCode != EXIT_SUCCESS)
		returnCode = nii_saveNII(pathoutname, hdr0, imgM, opts, dcmList[dcmSort[0].indx]);
#endif

#ifdef USING_DCM2NIIXFSWRAPPER
	hdr0.vox_offset = 352;

	mrifsStruct.hdr0 = hdr0;
	mrifsStruct.imgsz = nii_ImgBytes(hdr0);
	mrifsStruct.imgM = imgM;

	mrifsStruct_vector.push_back(mrifsStruct);
	// audit 2026-06-06 M5: transfer dicomfile/dicomlst ownership to the
	// vector entry; null the globals so nii_clrMrifsStruct() can't double-free.
	mrifsStruct.dicomfile = NULL;
	mrifsStruct.dicomlst = NULL;
	mrifsStruct.nDcm = 0;
	autoscalefactor_vector.push_back(ascalefactors);
#else
	free(imgM);
#endif
	if (isBIDSSidecar) {
		if (returnCode == EXIT_SUCCESS)
			reproinAppendProvenance(bidsPathoutname, dcmList[dcmSort[0].indx], opts);
		else
			removeBIDSSidecar(bidsPathoutname);
	}
#ifndef USING_R // R saves the original when a derived copy fails
	if ((eqCode == EXIT_FAILURE) || (cropCode == EXIT_FAILURE))
		returnCode = EXIT_FAILURE;
#endif
	if (dcmList[dcmSort[0].indx].xyzDim[0] > 1)
		returnCode = kEXIT_INCOMPLETE_VOLUMES_FOUND; // issue515
	return returnCode;								 // EXIT_SUCCESS;
} // saveDcm2NiiCore()

// Returns true when a single-frame MRS DICOM is named as a standalone
// water-reference acquisition (no main FID + no trailing companion; the
// DICOM itself IS the water reference). spec2nii lands these as `_mrsref`.
// Heuristic: vendor series-naming tokens that explicitly mark water
// suppression off / water-reference scan. Siemens dkd_von sLASER uses
// `wrsoff`; Philips uses `no_Water_Suppression`; generic vendors use
// `noWS` / `_mrsref`. Checks seriesDescription + protocolName +
// sequenceName + pulseSequenceName. Refactored out of saveDcm2NiiMRS so
// the same logic can be reused when MRSI / `_mrsiref` lands in Phase 6.
static bool mrsIsStandaloneWaterRef(const struct TDICOMdata *d) {
	if (d == NULL)
		return false;
	const char *naming[] = {d->seriesDescription, d->protocolName,
							d->sequenceName, d->pulseSequenceName};
	for (unsigned k = 0; k < sizeof(naming) / sizeof(naming[0]); k++) {
		const char *s = naming[k];
		if (s == NULL || s[0] == '\0')
			continue;
		if (strstr(s, "wrsoff") != NULL ||
			strstr(s, "wrs_off") != NULL ||
			strstr(s, "no_Water_Suppression") != NULL ||
			strstr(s, "no_water_suppression") != NULL ||
			strstr(s, "noWS") != NULL ||
			strstr(s, "_mrsref") != NULL)
			return true;
	}
	return false;
}

// Siemens MRS multi-echo total TE: the DICOM EchoTime tag (0018,0081)
// reports only alTE[0], but multi-echo sequences (e.g. sLASER) split the
// total echo across alTE[0..N] in the Phoenix Protocol. spec2nii
// dicomfunctions.py:649 sums alTE[*] until the first missing key — we
// mirror that here so downstream EchoTime emission matches. Reuses the
// existing siemensCsaAscii Phoenix parser (TCsaAscii.alTE was extended
// alongside alTI). Returns sum in microseconds, or 0.0 when CSA series
// header is absent / no alTE keys are present (no-op for the caller).
static double siemensMrsTotalEchoTimeUs(const char *filename, struct TDICOMdata *d) {
	if (d == NULL)
		return 0.0;
	if (d->manufacturer != kMANUFACTURER_SIEMENS)
		return 0.0;
	if (d->CSA.SeriesHeader_offset < 1 || d->CSA.SeriesHeader_length < 1)
		return 0.0;
	float shimSetting[8];
	char protocolName[kDICOMStrLarge], fmriExternalInfo[kDICOMStrLarge],
		coilID[kDICOMStrLarge], consistencyInfo[kDICOMStrLarge],
		coilElements[kDICOMStrLarge], pulseSequenceDetails[kDICOMStrLarge],
		wipMemBlock[kDICOMStrExtraLarge];
	// H1 fix (audit 2026-06-07 round-5): zero-init so the helper's early
	// returns (fopen / size / malloc / fread / no-ASCCONV-marker paths)
	// don't leave alTE[] as stack garbage. Without this, the sum below can
	// see positive float bit-patterns and corrupt d0->TE downstream. Zero
	// is not NaN so it survives the `!=` sentinel; siemensMrsTotalEchoTimeUs
	// then returns 0.0 → no `> 0.0` gate trip → no TE overwrite. The other
	// five siemensCsaAscii callers don't read alTE[]; fixing them too would
	// expand scope without a corpus driver, so they're left.
	TCsaAscii csaAscii = {};
	siemensCsaAscii(filename, &csaAscii, d->CSA.SeriesHeader_offset,
					d->CSA.SeriesHeader_length, shimSetting, coilID, consistencyInfo,
					coilElements, pulseSequenceDetails, fmriExternalInfo, protocolName,
					wipMemBlock);
	double sum = 0.0;
	bool found = false;
	for (int k = 0; k < kMaxWipFree; k++) {
		// NaN (readKeyFloatNan sentinel on miss) marks end of contiguous list.
		if (csaAscii.alTE[k] != csaAscii.alTE[k])
			break;
		sum += (double)csaAscii.alTE[k];
		found = true;
	}
	return found ? sum : 0.0;
}

// MR Spectroscopy converter — handles MR Spectroscopy Storage SOP class
// DICOMs (SOP UID 1.2.840.10008.5.1.4.1.1.4.2). Each input DICOM carries a
// single FID (free-induction decay) in the (5600,0020) Spectroscopy Data
// tag as interleaved real/imag float32. N input DICOMs are stacked along
// NIfTI dim[5] as separate "averages" / coil channels / repetitions; output
// shape is [1, 1, 1, DataPointColumns, N] with datatype DT_COMPLEX64.
//
// Affine, dwell time, spectral metadata, and the XA-vs-VX phase convention
// are ported from spec2nii (BSD-3-Clause, William Clarke, U. Oxford 2020).
// Reference: spec2nii/Siemens/dicomfunctions.py and
// spec2nii/dcm2niiOrientation/orientationFuncs.py. Covers Siemens VB/VE/XA
// SVS, Philips classic SVS, and UIH SVS; emits `_svs` and `_mrsref` (Philips
// 2× companion via the parallel fidRef buffer + standalone water-reference
// relabel via `wrsoff` / `no_Water_Suppression` series-name tokens). MRSI
// `_unloc` is deferred — no corpus driver. `_mrsi` is now handled by the
// sibling `saveDcm2NiiMRSI()` below; this function only writes SVS.

// --- NIfTI-MRS header extension (ecode 44) ---------------------------------
// Embeds the spectroscopy metadata as a JSON extension INSIDE the .nii(.gz),
// in addition to the BIDS sidecar, so a tool can read SVS/MRSI parameters
// directly from the NIfTI (e.g. sandboxed drag-and-drop where the paired JSON
// is unreadable). Mirrors spec2nii's hdr_ext. All values come from TDICOMdata
// fields already parsed for the sidecar. Spec: https://wtclarke.github.io/mrs_nifti_standard/
static void mrsAddStrIf(cJSON *root, const char *key, const char *val) {
	if (val && val[0])
		cJSON_AddStringToObject(root, key, val);
}
static const char *mrsManufacturerStr(int m) {
	switch (m) {
	case kMANUFACTURER_SIEMENS: return "Siemens";
	case kMANUFACTURER_GE: return "GE";
	case kMANUFACTURER_PHILIPS: return "Philips";
	case kMANUFACTURER_UIH: return "UIH";
	case kMANUFACTURER_CANON: return "Canon";
	case kMANUFACTURER_ELEKTA: return "Elekta";
	case kMANUFACTURER_VARIAN: return "Varian";
	case kMANUFACTURER_HOLOGIC: return "Hologic";
	case kMANUFACTURER_BRUKER: return "Bruker";
	default: return "";
	}
}
// Returns a malloc'd JSON string (caller frees), or NULL on alloc failure.
static char *mrsHdrExtJson(struct TDICOMdata d, struct nifti_1_header hdr,
						   struct TDCMsort dcmSort[], int nConvert, struct TSearchList *nameList,
						   struct TDCMopts opts) {
	// NIfTI-MRS requires SpectrometerFrequency + ResonantNucleus. If the parser
	// lacked them, do NOT fabricate a valid-looking extension (the sidecar
	// already warns) — return NULL so the writer emits a plain NIfTI.
	if ((d.imagingFrequency <= 0.0) || (d.resonantNucleus[0] == '\0'))
		return NULL;
	cJSON *root = cJSON_CreateObject();
	if (!root)
		return NULL;
	// --- required ---
	cJSON *sf = cJSON_CreateArray();
	cJSON_AddItemToArray(sf, cJSON_CreateNumber(d.imagingFrequency));
	cJSON_AddItemToObject(root, "SpectrometerFrequency", sf);
	cJSON *rn = cJSON_CreateArray();
	cJSON_AddItemToArray(rn, cJSON_CreateString(d.resonantNucleus));
	cJSON_AddItemToObject(root, "ResonantNucleus", rn);
	// --- dimension tags: the 5th NIfTI axis is the dynamic/averaging axis
	// (a singleton when there is one transient). spec2nii emits dim_5=DIM_DYN
	// for both SVS and MRSI regardless of whether dim[0] is 4 or 5, and the
	// nifti_mrs validator accepts it; mirror that for parity. ---
	cJSON_AddStringToObject(root, "dim_5", "DIM_DYN");
	// --- standard-defined (optional; emit when known) ---
	double sw = mrsSpectralWidthHz(&d);
	if (sw > 0)
		cJSON_AddNumberToObject(root, "SpectralWidth", sw);
	if (d.TE > 0)
		cJSON_AddNumberToObject(root, "EchoTime", d.TE / 1000.0);
	if (d.TR > 0)
		cJSON_AddNumberToObject(root, "RepetitionTime", d.TR / 1000.0);
	// InversionTime: spec2nii and the dcm2niix sidecar emit 0.0 even for
	// non-inversion sequences, so emit unconditionally for parity.
	cJSON_AddNumberToObject(root, "InversionTime", d.TI / 1000.0);
	if (d.flipAngle > 0)
		cJSON_AddNumberToObject(root, "ExcitationFlipAngle", d.flipAngle);
	mrsAddStrIf(root, "Manufacturer", mrsManufacturerStr(d.manufacturer));
	mrsAddStrIf(root, "ManufacturersModelName", d.manufacturersModelName);
	mrsAddStrIf(root, "DeviceSerialNumber", d.deviceSerialNumber);
	mrsAddStrIf(root, "SoftwareVersions", d.softwareVersions);
	mrsAddStrIf(root, "InstitutionName", d.institutionName);
	mrsAddStrIf(root, "InstitutionAddress", d.institutionAddress);
	mrsAddStrIf(root, "TxCoil", d.transmitCoilName);
	mrsAddStrIf(root, "RxCoil", d.coilName);
	// d.sequenceName is empty on the XA line (it uses (0018,9005) PulseSequenceName);
	// promote it like the sidecar does (~L2156) so SequenceName matches spec2nii.
	mrsAddStrIf(root, "SequenceName", d.sequenceName[0] ? d.sequenceName : d.pulseSequenceName);
	mrsAddStrIf(root, "ProtocolName", d.protocolName);
	mrsAddStrIf(root, "PatientPosition", d.patientOrient);
	// Patient-identifying block: mirror the BIDS sidecar gate (nii_SaveBIDSX
	// ~L2065) so `-ba y` (full anon) and `-ba o` (omit PII) strip these from the
	// embedded extension exactly as they do from the .json — no PII may survive
	// in the NIfTI when it is stripped from the sidecar.
	if (!opts.isAnonymizeBIDS && !opts.isOmitPiiBIDS) {
		mrsAddStrIf(root, "PatientName", d.patientName);
		mrsAddStrIf(root, "PatientID", d.patientID);
		if (d.patientWeight > 0)
			cJSON_AddNumberToObject(root, "PatientWeight", d.patientWeight);
		mrsAddStrIf(root, "PatientDoB", d.patientBirthDate);
		if (d.patientSex == 'M' || d.patientSex == 'F' || d.patientSex == 'O') {
			char sex[2] = {d.patientSex, '\0'};
			cJSON_AddStringToObject(root, "PatientSex", sex);
		}
	}
	cJSON_AddBoolToObject(root, "WaterSuppressed", !d.isMrsRef);
	// VOI 4x4 (excitation volume), shared computation with the sidecar. spec2nii
	// emits this for MRSI; for SVS it omits it (the voxel == the image extent),
	// but the dcm2niix sidecar emits it for both, so we follow the sidecar gate.
	double voi[4][4];
	if (mrsVoiMatrix(&d, voi)) {
		cJSON *vm = cJSON_CreateArray();
		for (int r = 0; r < 4; r++) {
			cJSON *row = cJSON_CreateArray();
			for (int c = 0; c < 4; c++)
				cJSON_AddItemToArray(row, cJSON_CreateNumber(voi[r][c]));
			cJSON_AddItemToArray(vm, row);
		}
		cJSON_AddItemToObject(root, "VOI", vm);
	}
	cJSON_AddStringToObject(root, "ConversionMethod", "dcm2niix " kDCMdate);
	// kSpace: image-domain data, false on all three spatial axes.
	cJSON *ks = cJSON_CreateArray();
	for (int i = 0; i < 3; i++)
		cJSON_AddItemToArray(ks, cJSON_CreateBool(false));
	cJSON_AddItemToObject(root, "kSpace", ks);
	// OriginalFile: source DICOM basenames. Filenames can encode identifiers, so
	// drop the list under BOTH `-ba y` (full anon) and `-ba o` (omit PII) — same
	// gate as the patient block. Strip POSIX and Windows separators so no
	// directory tree leaks into the basename.
	if (!opts.isAnonymizeBIDS && !opts.isOmitPiiBIDS) {
		cJSON *of = cJSON_CreateArray();
		for (int i = 0; i < nConvert; i++) {
			const char *p = nameList->str[dcmSort[i].indx];
			const char *b = strrchr(p, '/');
			const char *bw = strrchr(p, '\\');
			if (bw > b)
				b = bw;
			cJSON_AddItemToArray(of, cJSON_CreateString(b ? b + 1 : p));
		}
		cJSON_AddItemToObject(root, "OriginalFile", of);
	}
	// ponytail: ConversionTime omitted — optional + volatile, and dropping it
	// keeps our own regression output deterministic. Add via time()/strftime if
	// a consumer needs it.
	// Fail closed: a cJSON alloc failure makes AddItemToObject a silent no-op, so
	// verify the NIfTI-MRS required arrays (+ the unconditional dim_5) actually
	// landed. If not, emit no extension — the writer falls back to a plain NIfTI
	// rather than a half-built header. Mirrors the physio post-attach check.
	cJSON *sfChk = cJSON_GetObjectItem(root, "SpectrometerFrequency");
	cJSON *rnChk = cJSON_GetObjectItem(root, "ResonantNucleus");
	if (!sfChk || !cJSON_IsArray(sfChk) || (cJSON_GetArraySize(sfChk) < 1) ||
		!rnChk || !cJSON_IsArray(rnChk) || (cJSON_GetArraySize(rnChk) < 1) ||
		!cJSON_GetObjectItem(root, "dim_5")) {
		cJSON_Delete(root);
		return NULL;
	}
	char *s = cJSON_PrintUnformatted(root);
	cJSON_Delete(root);
	return s;
}

// The MRS/MRSI writers bypass saveDcm2NiiCore, which is where the standard
// "Convert N DICOM as ..." line is printed; without this a warning emitted by
// the MRS path cannot be associated with the NIfTI that was written. Mirrors
// saveDcm2NiiCore: suppresses the output path under the FS wrapper build, and
// includes the 5th (dynamics) axis for multi-dynamic MRS — dim[4] is spectral
// points, so a dim[1..4]-only line would make multi-dynamic SVS look single.
static void mrsReportConvert(int nConvert, const char *pathoutname, struct nifti_1_header hdr) {
	bool has5 = (hdr.dim[0] >= 5) && (hdr.dim[5] > 1);
#ifndef USING_DCM2NIIXFSWRAPPER
	if (has5)
		printMessage("Convert %d DICOM as %s (%dx%dx%dx%dx%d)\n", nConvert, pathoutname, hdr.dim[1], hdr.dim[2], hdr.dim[3], hdr.dim[4], hdr.dim[5]);
	else
		printMessage("Convert %d DICOM as %s (%dx%dx%dx%d)\n", nConvert, pathoutname, hdr.dim[1], hdr.dim[2], hdr.dim[3], hdr.dim[4]);
#else
	(void)pathoutname;
	if (has5)
		printMessage("Convert %d DICOM (%dx%dx%dx%dx%d)\n", nConvert, hdr.dim[1], hdr.dim[2], hdr.dim[3], hdr.dim[4], hdr.dim[5]);
	else
		printMessage("Convert %d DICOM (%dx%dx%dx%d)\n", nConvert, hdr.dim[1], hdr.dim[2], hdr.dim[3], hdr.dim[4]);
#endif
}

// JSON sidecar pass for the MRS/MRSI writers. TDTI4D is several MB, so it is
// heap-allocated. `initTDTI4D` sets the "unset" sentinels so the PET-flavored
// BEP009 emission gates in nii_SaveBIDSX don't fire on MRS; without it,
// dim[4]-long zero arrays of `DecayCorrectionFactor` / `FrameTimesStart` leak
// in (commit 33da307).
static void mrsSaveBIDS(char pathoutname[], const struct TDICOMdata *d, const struct TDCMopts *opts, struct nifti_1_header *h, const char *filename) {
	struct TDTI4D *dti4D = (struct TDTI4D *)malloc(sizeof(struct TDTI4D));
	if (dti4D == NULL) {
		printWarning("MRS: malloc failed for sidecar buffer; skipping JSON sidecar\n");
		return;
	}
	initTDTI4D(dti4D);
	nii_SaveBIDSX(pathoutname, *d, *opts, h, filename, dti4D);
	free(dti4D);
}

// Water-reference companion name: the last `tag` in the file name (never a folder) becomes "_mrsref", else "_mrsref" is appended.
// Applies the -w policy as nii_createFilename does for the main name (conflicts are with images, so pairs stay matched under -b o, which never deletes one). false: write no companion.
static bool mrsRefPath(const char *path, const char *tag, char *out, size_t n, struct TDCMopts opts) {
	const char *name = strrchr(path, kPathSeparator);
	name = (name != NULL) ? name + 1 : path;
	const char *last = NULL;
	for (const char *hit = strstr(name, tag); hit != NULL; hit = strstr(hit + 1, tag))
		last = hit;
	int len = (last != NULL) ? snprintf(out, n, "%.*s_mrsref%s", (int)(last - path), path, last + strlen(tag)) : snprintf(out, n, "%s_mrsref", path);
	if ((len < 0) || (len + 1 >= (int)n)) {
		printWarning("MRS: _mrsref path overflows buffer; dropping companion\n");
		return false;
	}
	if (!niiExists(out))
		return true;
	if (opts.nameConflictBehavior == kNAME_CONFLICT_OVERWRITE) {
		printWarning("Overwriting existing file with the name %s\n", out);
		if (!opts.isOnlyBIDS)
			niiDelete(out);
		return true;
	}
	if (opts.nameConflictBehavior == kNAME_CONFLICT_ADD_SUFFIX) {
		for (char c = 'a'; c <= 'z'; c++) {
			out[len] = c;
			out[len + 1] = '\0';
			if (!niiExists(out))
				return true;
		}
	}
	printWarning("Skipping existing file named %s\n", out);
	return false;
}

static int saveDcm2NiiMRS(int nConvert, struct TDCMsort dcmSort[],
						  struct TDICOMdata dcmList[],
						  struct TSearchList *nameList,
						  struct TDCMopts opts) {
	if (nConvert < 1)
		return EXIT_FAILURE;
	struct TDICOMdata *d0 = &dcmList[dcmSort[0].indx];
	// Foreign save formats (MGH / NRRD / BJNIfTI) don't support DT_COMPLEX64,
	// and the BJNIfTI complex-split path has a header/data shape mismatch.
	// Reject early so we don't read the FID buffer just to fail at the writer.
	if (opts.saveFormat != kSaveFormatNIfTI) {
		printError("MRS: only NIfTI output (-e n) is supported; rerun without alternate save format\n");
		return EXIT_FAILURE;
	}
	// Phase 6: MRSI dispatch. MRSpectroscopyAcquisitionType ROW / PLANE /
	// VOLUME carry spatial CSI data; route to saveDcm2NiiMRSI for the
	// spatially-packed writer. Forward declared below saveDcm2NiiMRS.
	// Classic VB/VE Siemens MRSI uses the CSA Non-Image SOP and has no
	// public (0018,9200) tag; the CSA reader populates xyzDim from CSA
	// `Rows` / `Columns` / `NumberOfFrames` (nii_dicom.cpp Phase 6 block).
	// Any spatial grid > 1 voxel on either in-plane axis or > 1 frame
	// signals MRSI in that case.
	bool hasSpatialGridForMrsi = (d0->xyzDim[1] > 1) || (d0->xyzDim[2] > 1) ||
								 (d0->xyzDim[3] > 1);
	if (d0->mrsAcqType == kMRSAcqRow || d0->mrsAcqType == kMRSAcqPlane ||
		d0->mrsAcqType == kMRSAcqVolume ||
		(d0->mrsAcqType == kMRSAcqNone && hasSpatialGridForMrsi)) {
		extern int saveDcm2NiiMRSI(int nConvert, struct TDCMsort dcmSort[],
								   struct TDICOMdata dcmList[],
								   struct TSearchList *nameList,
								   struct TDCMopts opts);
		return saveDcm2NiiMRSI(nConvert, dcmSort, dcmList, nameList, opts);
	}
	int N_pts = d0->dataPointColumns;
	if (N_pts <= 0) {
		printError("MRS: DataPointColumns (0028,9002) not set; cannot determine FID length\n");
		return EXIT_FAILURE;
	}
	int N_files = nConvert;
	// P2.d Philips Enhanced multi-dynamic SVS: a single Enhanced DICOM packs
	// `nframes × spec_points` interleaved complex floats in (5600,0020).
	// spec2nii's _process_philips_svs_new reshapes to (spec_points, nframes);
	// we mirror that by computing nDynPerFile from the actual payload size
	// AFTER the _mrsref reference-pair case is excluded. The byte-multiplier
	// approach (vs reading NumberOfFrames directly) sidesteps the conflict
	// with the classic 2-frame Philips SVS where NumberOfFrames=2 carries
	// [main_FID, water_ref_FID] not 2 dynamics — that case has multiplier=2
	// and stays on the existing _mrsref companion path below. Multipliers
	// >= 3 are treated as dynamics (svsWSAntCing 32, press_mega 297, etc.).
	// Multiplier must agree across N_files; otherwise we drop to nDynPerFile=1
	// and the per-file mismatch is caught by the FID-size check in the read
	// loop. MEGA-PRESS edit-on/off + reference-frame interpretation moves to
	// tools/mrs_post.py per the MRS split policy (see CLAUDE.md "MRS split
	// policy" and dcm_qa_mrs/caveats.md); press_mega lands here as
	// raw dim[5]=297 (288 main + 9 ref frames, no reorder, no drop), and
	// the Python tool reshapes to (1024, 144, 2) with edit ON/OFF + paired
	// _mrsref in post.
	size_t single_frame_bytes = (size_t)N_pts * 2 * sizeof(float);
	int nDynPerFile = 1;
	if (d0->manufacturer == kMANUFACTURER_PHILIPS && N_files == 1 &&
		single_frame_bytes > 0 && d0->imageBytes > 0 &&
		((size_t)d0->imageBytes % single_frame_bytes) == 0) {
		int mult = (int)((size_t)d0->imageBytes / single_frame_bytes);
		if (mult >= 3)
			nDynPerFile = mult;
	}
	// M4 fix (audit round-5): widen the multiplication so the dim[5] range
	// check is correct even at pathological inputs. Signed int overflow on
	// `nDynPerFile * N_files` is UB and would silently bypass the > 32767
	// guard below.
	int64_t N_dyn64 = (int64_t)nDynPerFile * (int64_t)N_files;
	// NIfTI-1 stores `dim[k]` as int16. Anything above 32767 wraps to a
	// negative number after the (short) cast at header construction. Refuse
	// rather than silently produce a corrupt header.
	if (N_pts > 32767) {
		printError("MRS: DataPointColumns %d exceeds NIfTI-1 dim[4] limit (32767)\n", N_pts);
		return EXIT_FAILURE;
	}
	if (N_dyn64 > 32767) {
		printError("MRS: %lld effective dynamics exceeds NIfTI-1 dim[5] limit (32767)\n", (long long)N_dyn64);
		return EXIT_FAILURE;
	}
	int N_dyn = (int)N_dyn64;
	// Stack invariants. Every member of the series must agree on the values
	// the writer assumes from d0. Mixed series silently stack under d0's
	// metadata and the first DICOM's affine, so fail loud before reading
	// any FIDs. Geometry (orient + position + voxel size) is compared with
	// a float-tolerant epsilon — DICOM-stored values can have last-place
	// rounding noise across the per-frame entries of a multi-DICOM series.
	const float kGeomEps = 1e-4f;
	for (int i = 1; i < N_files; i++) {
		struct TDICOMdata *d = &dcmList[dcmSort[i].indx];
		if (!d->isMRS) {
			printError("MRS: DICOM %d is not MR Spectroscopy; refusing to stack\n", i);
			return EXIT_FAILURE;
		}
		if (d->dataPointColumns != N_pts) {
			printError("MRS: DICOM %d has DataPointColumns %d, expected %d\n",
					   i, d->dataPointColumns, N_pts);
			return EXIT_FAILURE;
		}
		// Tolerance: parse noise across per-file FD reads, or the float→
		// double promotion noise on CSA-derived widths, can drift the last
		// digit between files of the same series. 1e-6 relative tolerance
		// still rejects genuine acquisition-parameter mismatches (audit
		// 2026-06-07 M8). Use the canonical mrsSpectralWidthHz source so a
		// series with matching dwellTime but slightly noisy CSA spectralWidth
		// is not rejected (audit 2026-06-07 follow-up M3).
		double swD = mrsSpectralWidthHz(d);
		double swD0 = mrsSpectralWidthHz(d0);
		double swEps = fabs(swD0) * 1e-6;
		if (swEps < 1e-9) swEps = 1e-9;
		if (fabs(swD - swD0) > swEps) {
			printError("MRS: DICOM %d has SpectralWidth %g, expected %g\n",
					   i, swD, swD0);
			return EXIT_FAILURE;
		}
		if (d->isLittleEndian != d0->isLittleEndian) {
			printError("MRS: DICOM %d byte order disagrees with series; refusing to stack\n", i);
			return EXIT_FAILURE;
		}
		if (d->manufacturer != d0->manufacturer || d->isXA != d0->isXA) {
			printError("MRS: DICOM %d vendor/phase convention disagrees with series\n", i);
			return EXIT_FAILURE;
		}
		// Orientation (6 components) + Position (3 components).
		for (int k = 1; k <= 6; k++) {
			if (fabsf(d->orient[k] - d0->orient[k]) > kGeomEps) {
				printError("MRS: DICOM %d ImageOrientationPatient disagrees with d0; refusing to stack\n", i);
				return EXIT_FAILURE;
			}
		}
		for (int k = 1; k <= 3; k++) {
			if (fabsf(d->patientPosition[k] - d0->patientPosition[k]) > kGeomEps) {
				printError("MRS: DICOM %d ImagePositionPatient disagrees with d0; refusing to stack\n", i);
				return EXIT_FAILURE;
			}
		}
		// Voxel size: PixelSpacing[0/1] (-> xyzMM[1/2]) and SliceThickness
		// (-> d.zThick). Use zThick rather than xyzMM[3] because the latter
		// is set to SpacingBetweenSlices when present (gap-inclusive), but
		// MRS voxels have no slice grid so we want the thickness directly.
		for (int k = 1; k <= 2; k++) {
			if (fabsf(d->xyzMM[k] - d0->xyzMM[k]) > kGeomEps) {
				printError("MRS: DICOM %d PixelSpacing disagrees with d0; refusing to stack\n", i);
				return EXIT_FAILURE;
			}
		}
		if (fabsf(d->zThick - d0->zThick) > kGeomEps) {
			printError("MRS: DICOM %d SliceThickness disagrees with d0; refusing to stack\n", i);
			return EXIT_FAILURE;
		}
	}
	// Validate spatial tags before stamping sform_code=2. Zero / NaN / Inf,
	// non-positive voxel spacing, or two parallel row vectors would
	// otherwise be written as authoritative geometry. NaN/Inf checks use
	// the standard self-comparison idiom so we don't need <math.h>.
	bool orientFinite = true;
	for (int i = 1; i <= 6; i++)
		if (d0->orient[i] != d0->orient[i] || d0->orient[i] > 1e30 || d0->orient[i] < -1e30)
			orientFinite = false;
	// Row 1 and Row 2 must each have non-zero magnitude. A proper DICOM IOP
	// has unit rows. UIH MRS is the only known vendor that encodes IOP as
	// direction*VoxelSize (rows have magnitude == PixelSpacing); on that
	// branch we test the normalized cross product. For every other vendor
	// stay with the strict unit-magnitude check so a malformed non-UIH IOP
	// fails closed (sform_code=0 + warning) instead of being silently
	// renormalized by the writer below (audit 2026-06-07 H1).
	float r1mag = 0.0f, r2mag = 0.0f, crossmag = 0.0f;
	bool orientShapeOK = false;
	if (orientFinite) {
		float r1x = d0->orient[1], r1y = d0->orient[2], r1z = d0->orient[3];
		float r2x = d0->orient[4], r2y = d0->orient[5], r2z = d0->orient[6];
		r1mag = sqrtf(r1x * r1x + r1y * r1y + r1z * r1z);
		r2mag = sqrtf(r2x * r2x + r2y * r2y + r2z * r2z);
		if (d0->manufacturer == kMANUFACTURER_UIH) {
			if (r1mag > 0.5f && r2mag > 0.5f) {
				float u1x = r1x / r1mag, u1y = r1y / r1mag, u1z = r1z / r1mag;
				float u2x = r2x / r2mag, u2y = r2y / r2mag, u2z = r2z / r2mag;
				float cx = u1y * u2z - u1z * u2y;
				float cy = u1z * u2x - u1x * u2z;
				float cz = u1x * u2y - u1y * u2x;
				float crossUnit = sqrtf(cx * cx + cy * cy + cz * cz); // 1.0 when orthogonal
				orientShapeOK = (crossUnit > 0.5f);
			}
		} else {
			float cx = r1y * r2z - r1z * r2y;
			float cy = r1z * r2x - r1x * r2z;
			float cz = r1x * r2y - r1y * r2x;
			crossmag = sqrtf(cx * cx + cy * cy + cz * cz);
			orientShapeOK = (r1mag > 0.5f) && (r1mag < 1.5f) &&
							(r2mag > 0.5f) && (r2mag < 1.5f) &&
							(crossmag > 0.5f);
		}
	}
	bool posFinite = true;
	for (int i = 1; i <= 3; i++)
		if (d0->patientPosition[i] != d0->patientPosition[i] ||
			d0->patientPosition[i] > 1e30 || d0->patientPosition[i] < -1e30)
			posFinite = false;
	// MRS voxel size: PixelSpacing (xyzMM[1..2]) + SliceThickness (zThick).
	// zThick is the original DICOM SliceThickness (mm) without any
	// SpacingBetweenSlices gap added; xyzMM[3] is normally the same value
	// but gets replaced with spacing when SpacingBetweenSlices is set, so
	// it can over-state the SVS voxel size. Use the thickness directly.
	bool spacingOK = (d0->xyzMM[1] > 0.0f) && (d0->xyzMM[2] > 0.0f) && (d0->zThick > 0.0f);
	bool geomValid = orientFinite && orientShapeOK && posFinite && spacingOK;
	bool hasSpatialGrid = (d0->xyzDim[1] > 1) || (d0->xyzDim[2] > 1) || (d0->xyzDim[3] > 1);
	// Genuine non-spatial (unlocalized) FID: no spatial grid, no VOI localization,
	// and no valid orientation/position/voxel spacing. Distinguishes an acquisition
	// that is intentionally non-spatial (e.g. IR_fid T1 calibration, whole-coil FID)
	// from a localized single-voxel SVS or spatial MRSI whose geometry is merely
	// missing/corrupt — the warnings below then say "unlocalized" instead of the
	// misleading "missing or invalid". Note: hasVoiCenter is NOT a localization
	// signal here — the Siemens CSA path records a VoiPosition (often [0,0,0])
	// even for unlocalized FIDs, so the real discriminator is voxel size
	// (zThick + in-plane FoV), which is absent for a non-spatial acquisition.
	// Also require no EXPLICIT localization tag: an XA `(0018,9200)=SINGLE_VOXEL`
	// series with missing/invalid geometry is still a localized SVS (and below
	// gets _svs), so reporting it as non-spatial/Unknown would be contradictory.
	bool isNonSpatialFID = (d0->mrsAcqType == kMRSAcqNone) && !hasSpatialGrid && !geomValid &&
						   !(d0->zThick > 0.0f && d0->xyzMM[1] > 1.0f && d0->xyzMM[2] > 1.0f);

	size_t bytes_per_dicom = (size_t)N_pts * 2 * sizeof(float); // interleaved real/imag per single frame
	// P2.d: when each DICOM packs nDynPerFile frames (Philips Enhanced
	// multi-dynamic), the FID payload to allocate is bytes_per_dicom *
	// nDynPerFile per DICOM. Total dynamics across the stack = N_dyn.
	size_t bytes_per_dicom_total = bytes_per_dicom * (size_t)nDynPerFile;
	size_t total_bytes = bytes_per_dicom * (size_t)N_dyn;
	float *fid = (float *)malloc(total_bytes);
	if (fid == NULL) {
		printError("MRS: malloc failed for %zu bytes\n", total_bytes);
		return EXIT_FAILURE;
	}
	// Per-call (per series) warning gate for the oversized-payload partial
	// conversion case below. Audit 2026-06-07 L1: previous `static bool`
	// silenced the warning for the rest of the process after the first
	// series tripped it; now we only suppress on subsequent DICOMs of the
	// SAME series.
	bool warned_trailing_this_series = false;
	// _mrsref water-reference companion (P2.c / P4.4): Philips classic SVS
	// packs nframes × spec_points complex points in (5600,0020); a common
	// variant trails a water-reference FID immediately after the main FID,
	// so the per-DICOM payload is exactly 2× expected. spec2nii emits the
	// trailing chunk as <stem>_mrsref.nii.gz. We support that case here:
	// detect a consistent 2× multiplier across the stack, allocate a parallel
	// fidRef buffer, read each DICOM's trailing chunk into it, then emit a
	// companion NIfTI + sidecar after the main _svs files are written.
	int trailingMultiplier = 0;
	for (int i = 0; i < N_files; i++) {
		struct TDICOMdata *d = &dcmList[dcmSort[i].indx];
		if ((size_t)d->imageBytes < bytes_per_dicom_total ||
			((size_t)d->imageBytes % bytes_per_dicom_total) != 0) {
			// gate is enforced again in the read loop below; here we just
			// want a defensible multiplier read.
			trailingMultiplier = 0;
			break;
		}
		// Multiplier is measured AFTER accounting for the per-file dynamics
		// pack (P2.d): a Philips Enhanced single-DICOM 32-dyn file with NO
		// trailing companion has mult=1 (i.e. trail=0). The classic 2× case
		// (main + water-ref companion) still presents as mult=2 / trail=1.
		int mult = (int)((size_t)d->imageBytes / bytes_per_dicom_total);
		int trail = mult - 1;
		if (i == 0)
			trailingMultiplier = trail;
		else if (trail != trailingMultiplier) {
			trailingMultiplier = 0;
			break;
		}
	}
	// Only emit a companion for the canonical 2× case (main + 1 water-ref).
	// 3×+ multipliers are dynamics / edit-on-off / multi-coil — Phase 2.d
	// work that needs DIM_DYN / DIM_EDIT axis handling and is out of scope
	// for the _mrsref deliverable.
	bool emitMrsref = (trailingMultiplier == 1);
	float *fidRef = NULL;
	if (emitMrsref) {
		fidRef = (float *)malloc(total_bytes);
		if (fidRef == NULL) {
			printWarning("MRS: malloc failed for _mrsref companion buffer; skipping water-reference output\n");
			emitMrsref = false;
		}
	}
	// Read each DICOM's FID into the buffer (stacked along dim[5]).
	for (int i = 0; i < N_files; i++) {
		struct TDICOMdata *d = &dcmList[dcmSort[i].indx];
		// Philips classic SVS packs (5600,0020) with `nframes × spec_points`
		// complex points and a frequent variant carries a trailing water-
		// reference FID alongside the main one (the payload is therefore
		// 2× expected bytes for a single-frame, single-dynamic acquisition).
		// We accept any integer multiple — read only the first
		// `bytes_per_dicom` (the main FID) and ignore the rest. spec2nii
		// splits the trailing chunk into a separate _ref output; doing the
		// same is Philips multi-coil follow-on; see dcm_qa_mrs/caveats.md.
		if ((size_t)d->imageBytes < bytes_per_dicom_total ||
			((size_t)d->imageBytes % bytes_per_dicom_total) != 0) {
			printError("MRS: DICOM %d has FID size %d, expected %zu (or integer multiple)\n",
					   i, d->imageBytes, (size_t)bytes_per_dicom_total);
			free(fid);
			free(fidRef);
			return EXIT_FAILURE;
		}
		if (((size_t)d->imageBytes > bytes_per_dicom_total) && !warned_trailing_this_series) {
			if (emitMrsref) {
				printMessage("MRS: DICOM payload is 2x expected size; emitting _mrsref water-reference companion\n");
			} else {
				printWarning("MRS: DICOM payload is %dx expected size; using first FID only "
							 "(_mrsref companion only supported for exact 2x case)\n",
							 (int)((size_t)d->imageBytes / bytes_per_dicom_total));
			}
			warned_trailing_this_series = true;
		}
		FILE *f = fopen(nameList->str[dcmSort[i].indx], "rb");
		if (f == NULL) {
			printError("MRS: cannot open %s\n", nameList->str[dcmSort[i].indx]);
			free(fid);
			free(fidRef);
			return EXIT_FAILURE;
		}
		if (fseek(f, d->imageStart, SEEK_SET) != 0) {
			printError("MRS: fseek failed in %s\n", nameList->str[dcmSort[i].indx]);
			fclose(f);
			free(fid);
			free(fidRef);
			return EXIT_FAILURE;
		}
		// Each DICOM contributes nDynPerFile sequential frames; pack them
		// contiguously into the fid buffer starting at slot i × nDynPerFile.
		float *slot = fid + (size_t)i * nDynPerFile * N_pts * 2;
		if (fread(slot, 1, bytes_per_dicom_total, f) != bytes_per_dicom_total) {
			printError("MRS: short read from %s\n", nameList->str[dcmSort[i].indx]);
			fclose(f);
			free(fid);
			free(fidRef);
			return EXIT_FAILURE;
		}
		// Trailing water-reference FID immediately follows the main FID; read
		// it into the parallel buffer with the same indexing.
		if (emitMrsref && fidRef != NULL) {
			float *refSlot = fidRef + (size_t)i * nDynPerFile * N_pts * 2;
			if (fread(refSlot, 1, bytes_per_dicom_total, f) != bytes_per_dicom_total) {
				printWarning("MRS: short read for trailing water-reference FID in %s; dropping _mrsref companion\n",
							 nameList->str[dcmSort[i].indx]);
				free(fidRef);
				fidRef = NULL;
				emitMrsref = false;
			}
		}
		fclose(f);
		// Audit H2: the standard image pipeline byte-swaps non-native
		// transfer syntaxes via swapEndian; the MRS reader bypasses that.
		// XA-line Siemens always emits Explicit VR Little Endian, but
		// Explicit VR Big Endian MRS Storage is legal per the DICOM
		// standard (rare in practice) and we should not silently produce
		// corrupt complex data when one shows up. d->isLittleEndian is
		// populated by the DICOM parser; swap each float32 component
		// (2*N_pts of them) when the file was big-endian.
		if (!d->isLittleEndian) {
			nifti_swap_4bytes((size_t)N_pts * 2 * nDynPerFile, slot);
			if (emitMrsref && fidRef != NULL) {
				float *refSlot = fidRef + (size_t)i * nDynPerFile * N_pts * 2;
				nifti_swap_4bytes((size_t)N_pts * 2 * nDynPerFile, refSlot);
			}
		}
		// NumarisX (Siemens XA) phase convention: complex = real - 1j*imag,
		// i.e. negate the odd-indexed (imag) floats. Older VE/VX systems use
		// real + 1j*imag — no negation needed. See spec2nii
		// process_siemens_svs_xa vs process_siemens_svs_vx.
		// Phase-convention passes operate on all complex samples this DICOM
		// contributed (nDynPerFile × N_pts points). For single-dynamic stacks
		// nDynPerFile == 1 and the iteration count is unchanged.
		int N_complex_this_dicom = N_pts * nDynPerFile;
		if ((d->manufacturer == kMANUFACTURER_SIEMENS) && d->isXA) {
			// Preserve +0.0 in the imag channel — unconditional negation
			// produces -0.0, which is mathematically identical but differs
			// byte-for-byte from spec2nii's reference output.
			for (int p = 0; p < N_complex_this_dicom; p++)
				if (slot[2 * p + 1] != 0.0f)
					slot[2 * p + 1] = -slot[2 * p + 1];
			if (emitMrsref && fidRef != NULL) {
				float *refSlot = fidRef + (size_t)i * nDynPerFile * N_pts * 2;
				for (int p = 0; p < N_complex_this_dicom; p++)
					if (refSlot[2 * p + 1] != 0.0f)
						refSlot[2 * p + 1] = -refSlot[2 * p + 1];
			}
		}
		// Philips classic SVS conjugation (P2.c follow-up): spec2nii
		// philips_dcm.py:91 applies `.conj()` (imag negation) to the FID
		// before writing, with the comment "Data appears to require
		// conjugation to meet standard's conventions." The raw (5600,0020)
		// payload uses the opposite sign convention from NIfTI-MRS, so
		// without this step the imag channel comes out negated relative
		// to spec2nii — verified bit-equal on SV_phantom_center after the
		// negation. Same +0.0 preservation as the XA branch above.
		if (d->manufacturer == kMANUFACTURER_PHILIPS) {
			for (int p = 0; p < N_complex_this_dicom; p++)
				if (slot[2 * p + 1] != 0.0f)
					slot[2 * p + 1] = -slot[2 * p + 1];
			if (emitMrsref && fidRef != NULL) {
				float *refSlot = fidRef + (size_t)i * nDynPerFile * N_pts * 2;
				for (int p = 0; p < N_complex_this_dicom; p++)
					if (refSlot[2 * p + 1] != 0.0f)
						refSlot[2 * p + 1] = -refSlot[2 * p + 1];
			}
		}
	}
	// Build NIfTI-1 header.
	struct nifti_1_header hdr;
	memset(&hdr, 0, sizeof(hdr));
	hdr.sizeof_hdr = 348;
	memcpy(hdr.magic, "n+1\0", 4);
	hdr.datatype = DT_COMPLEX64; // 32; bitpix 64 = 2*float32
	hdr.bitpix = 64;
	hdr.dim[0] = (N_dyn > 1) ? 5 : 4;
	hdr.dim[5] = (short)N_dyn;
	hdr.dim[6] = 1;
	hdr.dim[1] = 1;
	hdr.dim[2] = 1;
	hdr.dim[3] = 1;
	hdr.dim[4] = (short)N_pts;
	hdr.dim[7] = 1;
	hdr.pixdim[0] = 1.0f;
	// F1 pixdim-mirror: pixdim must match the sform column norms below.
	// The sform build applies spec2nii's row1/row2 pixdim swap (m00 scales
	// the first column by py = xyzMM[2] = VoiReadoutFoV; m01 scales the
	// second by px = xyzMM[1] = VoiPhaseFoV), so the NIfTI x-axis carries
	// VoiReadoutFoV and the y-axis carries VoiPhaseFoV. Mirror that swap
	// in pixdim or the header reports per-axis voxel sizes that contradict
	// the affine. MIRROR site: AcquisitionVoxelSize emission in
	// nii_SaveBIDSX (grep "F1 pixdim-mirror" to locate both).
	hdr.pixdim[1] = (float)d0->xyzMM[2];
	hdr.pixdim[2] = (float)d0->xyzMM[1];
	hdr.pixdim[3] = (float)d0->zThick; // see px/py/pz comment below re: zThick vs xyzMM[3]
	// Spectral width: shared source-of-truth with the sidecar via
	// mrsSpectralWidthHz (see helper definition near line 1270). Both prefer
	// the Siemens private (0021,1142) integer-ns dwell over CSA-float
	// spectralWidth (audit 2026-06-07 H2).
	double mrsSpectralWidth = mrsSpectralWidthHz(d0);
	hdr.pixdim[4] = (mrsSpectralWidth > 0.0) ? (float)(1.0 / mrsSpectralWidth) : 1.0f;
	hdr.pixdim[5] = 1.0f;
	hdr.pixdim[6] = 1.0f;
	hdr.pixdim[7] = 1.0f;
	hdr.xyzt_units = NIFTI_UNITS_MM | NIFTI_UNITS_SEC;
	hdr.vox_offset = 352.0f;
	hdr.scl_slope = 1.0f;
	// Affine: port of spec2nii.dcm_to_nifti_orientation for XA SVS.
	// d->orient[1..6] = ImageOrientationPatient (row1 then row2, both unit
	// vectors in LPS). Third row = cross(row1, row2). spec2nii multiplies
	// by diag([PixelSpacing[1], PixelSpacing[0], SliceThickness]) — note
	// the row1/row2 pixdim swap — then negates the first two rows for the
	// LPS -> RAS conversion that NIfTI requires.
	double rx0 = d0->orient[1], rx1 = d0->orient[2], rx2 = d0->orient[3];
	double ry0 = d0->orient[4], ry1 = d0->orient[5], ry2 = d0->orient[6];
	// P2.b VolumeLocalizationSequence override: spec2nii reads SlabOrientation
	// from (0018,9126) directly (philips_dcm.py:339) instead of the per-frame
	// (0020,0037) ImageOrientationPatient. The two agree on 5 of 6 classic
	// Philips SVS phantoms in the corpus, but on SV_phantom_45deg_AP the
	// per-frame IOP carries slabs[1]+slabs[2] while spec2nii's path reads
	// slabs[0]+slabs[1]. When the parser captured two SlabOrientations, prefer
	// them on the Philips MRS branch so 45deg_AP and any other Enhanced-DICOM
	// MRS with the same quirk lands at sform parity. slabOrientCount == 0
	// means the tag was absent (classic-format Philips SVS, or non-Philips)
	// — fall through to the per-frame IOP path.
	if (d0->manufacturer == kMANUFACTURER_PHILIPS && d0->slabOrientCount >= 2) {
		rx0 = d0->slabOrient[1]; rx1 = d0->slabOrient[2]; rx2 = d0->slabOrient[3];
		ry0 = d0->slabOrient[4]; ry1 = d0->slabOrient[5]; ry2 = d0->slabOrient[6];
	}
	// P2.b Philips orientation handedness: spec2nii's `_enhanced_dcm_svs_to_orientation`
	// (philips_dcm.py:341) does `imageOrientationPatient *= -1` on both IOP
	// rows before building the rotation, so columns 0 and 1 of spec2nii's
	// sform are sign-flipped relative to dcm2niix's. Column 2 (slice = cross
	// of two negated rows) stays the same sign. Negation applies to both the
	// per-frame IOP source and the SlabOrientation source (spec2nii negates
	// after reading slabs at philips_dcm.py:341, before passing to
	// dcm_to_nifti_orientation).
	if (d0->manufacturer == kMANUFACTURER_PHILIPS) {
		rx0 = -rx0; rx1 = -rx1; rx2 = -rx2;
		ry0 = -ry0; ry1 = -ry1; ry2 = -ry2;
	}
	// F2: UIH MRS encodes IOP as direction * VoxelSize (rows have non-unit
	// magnitude that equals PixelSpacing). The voxel size is already carried
	// in xyzMM[]/zThick, so normalize the row vectors so the m_ij scalings
	// below don't double-count it. Gated on UIH so a hypothetical pre-scaled
	// IOP from another vendor doesn't get silently renormalized through this
	// path (audit 2026-06-07 H1 follow-up).
	if (d0->manufacturer == kMANUFACTURER_UIH) {
		double r1n = sqrt(rx0 * rx0 + rx1 * rx1 + rx2 * rx2);
		double r2n = sqrt(ry0 * ry0 + ry1 * ry1 + ry2 * ry2);
		if (r1n > 1.001) { rx0 /= r1n; rx1 /= r1n; rx2 /= r1n; }
		if (r2n > 1.001) { ry0 /= r2n; ry1 /= r2n; ry2 /= r2n; }
	}
	double rz0 = rx1 * ry2 - rx2 * ry1;
	double rz1 = rx2 * ry0 - rx0 * ry2;
	double rz2 = rx0 * ry1 - rx1 * ry0;
	// Use zThick directly for the slice-direction component — xyzMM[3] gets
	// rewritten to SpacingBetweenSlices when present, which over-states the
	// SVS voxel size.
	double px = d0->xyzMM[1], py = d0->xyzMM[2], pz = d0->zThick;
	double m00 = rx0 * py, m01 = ry0 * px, m02 = rz0 * pz;
	double m10 = rx1 * py, m11 = ry1 * px, m12 = rz1 * pz;
	double m20 = rx2 * py, m21 = ry2 * px, m22 = rz2 * pz;
	double tx = d0->patientPosition[1];
	double ty = d0->patientPosition[2];
	double tz = d0->patientPosition[3];
	// F2: UIH SVS expects a half-voxel shift in the first two axes (matches
	// spec2nii uih.py with half_shift=True). The shift is [0.5, 0.5, 0] @
	// M_RAS.T where M_RAS = diag(-1,-1,1) * M built above. Skip for non-UIH
	// vendors so the existing Siemens/Philips parity is unchanged.
	double sx = 0.0, sy = 0.0, sz = 0.0;
	if (d0->manufacturer == kMANUFACTURER_UIH) {
		sx = -0.5 * (m00 + m01);
		sy = -0.5 * (m10 + m11);
		sz = 0.5 * (m20 + m21);
	}
	if (geomValid) {
		hdr.srow_x[0] = (float)(-m00);
		hdr.srow_x[1] = (float)(-m01);
		hdr.srow_x[2] = (float)(-m02);
		hdr.srow_x[3] = (float)(-tx + sx);
		hdr.srow_y[0] = (float)(-m10);
		hdr.srow_y[1] = (float)(-m11);
		hdr.srow_y[2] = (float)(-m12);
		hdr.srow_y[3] = (float)(-ty + sy);
		hdr.srow_z[0] = (float)m20;
		hdr.srow_z[1] = (float)m21;
		hdr.srow_z[2] = (float)m22;
		hdr.srow_z[3] = (float)(tz + sz);
		hdr.sform_code = NIFTI_XFORM_ALIGNED_ANAT; // 2
	} else {
		// Audit M3: zero / NaN / Inf in orient/position would otherwise be
		// stamped as authoritative geometry. Leave sform_code=0 and warn so
		// the user knows the spatial transform is not encoded.
		// Non-spatial FID gets ONE laconic warning here (covers both the
		// sform_code=0 and the no-BidsGuess consequence); the second warning at
		// the BidsGuess site below is suppressed for this case via isNonSpatialFID.
		if (isNonSpatialFID)
			printWarning("MRS: non-spatial (unlocalized) FID — no geometry (sform_code=0), no BIDS class (Unknown/)\n");
		else
			printWarning("MRS: spatial tags (orient/position/spacing) missing or invalid; emitting sform_code=0\n");
		hdr.sform_code = NIFTI_XFORM_UNKNOWN;
	}
	hdr.qform_code = NIFTI_XFORM_UNKNOWN; // qform left empty (matches spec2nii)
	// Audit H4 sanity check: the writer derives byte count from the header.
	// If anything mismatches (e.g. NIfTI internal accounting changes), bail
	// rather than write a truncated or oversized file.
	if (nii_ImgBytes(hdr) != total_bytes) {
		printError("MRS: header byte count (%zu) != FID buffer (%zu); aborting\n",
				   nii_ImgBytes(hdr), total_bytes);
		free(fid);
		free(fidRef);
		return EXIT_FAILURE;
	}
	// Detect a standalone water-reference acquisition (no trailing FID, but
	// the whole DICOM IS the water reference). spec2nii lands these as
	// _mrsref. Only fire when the trailing-FID detection above did NOT
	// already classify the file (emitMrsref==false): if a Philips classic
	// DICOM is BOTH 2× payload AND named "no_Water_Suppression", the
	// trailing-FID case wins (main SVS + ref companion). Naming heuristic
	// lives in `mrsIsStandaloneWaterRef()` above so Phase 6 MRSI can reuse it.
	bool isStandaloneMrsRef = !emitMrsref && mrsIsStandaloneWaterRef(d0);
	// BidsGuess: emit ["mrs","_svs"] only when we have positive SVS evidence.
	// kMRSAcqSingleVoxel is the explicit (0018,9200) signal. For
	// kMRSAcqNone (Numaris4 / VB/VE classic — no (0018,9200) at all), require
	// CSA VOI corroboration (VoiThickness AND VoiPhaseFoV populated above
	// sentinels) before claiming SVS. Without either, leave bidsDataType
	// empty so the file lands in Unknown/ rather than getting a misleading
	// _svs label — guards against classic Siemens CSI/MRSI inputs (which
	// reach this writer when (0018,9200) is absent) being mislabeled as
	// singleton SVS (audit 2026-06-07 H3).
	// MRSI negative evidence: classic Siemens CSI/MRSI files set Rows / Columns
	// (and optionally NumberOfFrames) > 1 to encode the spatial grid; SVS files
	// always have all three == 1. When (0018,9200) is absent, reject as not-SVS
	// when ANY spatial dim is > 1 — guards against classic CSI/MRSI inputs
	// (sm_classic, VB/VE 3D CSI, voi_in_mrsi) being mislabeled _svs even when
	// they carry VOI tags (audit 2026-06-07 round-3 H2).
	bool isSVSConfirmed = (d0->mrsAcqType == kMRSAcqSingleVoxel) ||
						  (d0->mrsAcqType == kMRSAcqNone && !hasSpatialGrid &&
						   d0->zThick > 0.0f &&
						   d0->xyzMM[1] > 1.0f && d0->xyzMM[2] > 1.0f);
	if (isSVSConfirmed) {
		strcpy(d0->CSA.bidsDataType, "mrs");
		if (isStandaloneMrsRef) {
			strcpy(d0->CSA.bidsEntitySuffix, "_mrsref");
			d0->isMrsRef = true;
		} else {
			strcpy(d0->CSA.bidsEntitySuffix, "_svs");
		}
	} else if (!isNonSpatialFID) {
		// isNonSpatialFID already warned once at the sform site above.
		printWarning("MRS: MRSpectroscopyAcquisitionType absent and CSA VOI evidence missing; not emitting BidsGuess _svs (file lands in Unknown/)\n");
	}
	// Siemens multi-echo MRS (e.g. sLASER): the DICOM EchoTime tag (0018,0081)
	// only reports alTE[0]; the pulse sequence's true total TE is the sum of
	// alTE[0..N] from the Phoenix Protocol. Override d0->TE before filename
	// generation + sidecar emission so both reflect the corrected value. For
	// single-echo MRS the helper returns alTE[0] alone (no-op) and for non-
	// Siemens vendors it returns 0.0 (skip). Helper definition above.
	double totalTeUs = siemensMrsTotalEchoTimeUs(nameList->str[dcmSort[0].indx], d0);
	if (totalTeUs > 0.0)
		d0->TE = (float)(totalTeUs / 1000.0); // us -> ms (d.TE units)
	// Generate filename + save NIfTI body via the standard writer (handles
	// .nii vs .nii.gz, output-dir, conflict resolution).
	char pathoutname[2048] = "";
	if (nii_createFilename(*d0, pathoutname, opts) == EXIT_FAILURE) {
		free(fid);
		free(fidRef);
		return EXIT_FAILURE;
	}
	if (strlen(pathoutname) < 1) {
		free(fid);
		free(fidRef);
		return EXIT_FAILURE;
	}
	char *mrsExt = mrsHdrExtJson(*d0, hdr, dcmSort, nConvert, nameList, opts);
	int ret = nii_saveNII(pathoutname, hdr, (unsigned char *)fid, opts, *d0, mrsExt);
	free(mrsExt);
	// Report the saved output (see mrsReportConvert: the MRS path bypasses
	// saveDcm2NiiCore's standard "Convert ..." line, so a warning above would
	// otherwise have no associated NIfTI).
	if (ret == EXIT_SUCCESS)
		mrsReportConvert(nConvert, pathoutname, hdr);
	// JSON sidecar via the existing writer — most fields (TR, TE, FlipAngle,
	// ProtocolName, ...) are still meaningful for MRS, and the MRS-specific
	// emissions (SpectralWidth, DwellTime, TransmitterFrequency,
	// ResonantNucleus, DataPointColumns) are gated on d.isMRS inside
	// nii_SaveBIDSX.
	if (ret == EXIT_SUCCESS)
		mrsSaveBIDS(pathoutname, d0, &opts, &hdr, nameList->str[dcmSort[0].indx]);
	// _mrsref companion writer (P2.c / P4.4): emits the trailing water-
	// reference FID as <stem>_mrsref.nii(.gz) + <stem>_mrsref.json, named by mrsRefPath.
	// Sidecar is identical to the main except WaterSuppressed flips to
	// false (d.isMrsRef gates the emission in nii_SaveBIDSX).
	if (ret == EXIT_SUCCESS && emitMrsref && fidRef != NULL) {
		char refPath[2048] = "";
		if (!mrsRefPath(pathoutname, "_svs", refPath, sizeof(refPath), opts)) {
			free(fidRef);
			fidRef = NULL;
		}
		if (fidRef != NULL) {
			// Build a companion-flavoured TDICOMdata: same metadata but
			// flag isMrsRef so the sidecar emits WaterSuppressed=false, and
			// override the BIDS entity suffix so any downstream consumer
			// sees the companion's identity.
			struct TDICOMdata dRef = *d0;
			dRef.isMrsRef = true;
			strcpy(dRef.CSA.bidsDataType, "mrs");
			strcpy(dRef.CSA.bidsEntitySuffix, "_mrsref");
			char *mrsExtRef = mrsHdrExtJson(dRef, hdr, dcmSort, nConvert, nameList, opts);
			int retRef = nii_saveNII(refPath, hdr, (unsigned char *)fidRef, opts, dRef, mrsExtRef);
			free(mrsExtRef);
			if (retRef == EXIT_SUCCESS) {
				mrsSaveBIDS(refPath, &dRef, &opts, &hdr, nameList->str[dcmSort[0].indx]);
			} else {
				printWarning("MRS: _mrsref companion NIfTI write failed (path %s)\n", refPath);
			}
		}
	}
	free(fid);
	free(fidRef);
	return ret;
}

// Phase 6 MRSI writer. Handles MRSpectroscopyAcquisitionType ROW / PLANE /
// VOLUME — single-file Enhanced DICOM only for this first landing. spec2nii
// path: dicomfunctions.py:process_siemens_csi_xa (XA Enhanced CSI). Spatial
// dims (Rows, Columns, NumberOfFrames) packed on NIfTI dim[1..3]; spectral
// on dim[4]. Phase convention: NumarisX (XA) negates imag, Numaris4 (VB/VE)
// does not — mirrors the SVS path's existing `d->isXA` branch.
//
// DICOM byte order in (5600,0020) for Enhanced CSI: spectral varies fastest,
// then column, then row, then slice. Numpy reshape((slices,rows,cols,spec))
// + moveaxis((0,1,2),(2,1,0)) gives (cols,rows,slices,spec) with new[c][r][s][p]
// = old[s][r][c][p]. NIfTI Fortran-order layout has dim[1]=cols varying
// fastest, so we transpose with an explicit nested loop below.
// part 0 writes the main CSI and sets *nParts and pathoutname; part 1 the Philips water reference.
static int saveDcm2NiiMRSIPart(int nConvert, struct TDCMsort dcmSort[],
					struct TDICOMdata dcmList[],
					struct TSearchList *nameList,
					struct TDCMopts opts, int part, int *nParts, char *pathoutname) {
	if (nConvert < 1)
		return EXIT_FAILURE;
	struct TDICOMdata *d0 = &dcmList[dcmSort[0].indx];
	if (opts.saveFormat != kSaveFormatNIfTI) {
		printError("MRSI: only NIfTI output (-e n) is supported\n");
		return EXIT_FAILURE;
	}
	if (nConvert != 1) {
		printError("MRSI: multi-DICOM CSI stacking not yet implemented (got %d files)\n", nConvert);
		return EXIT_FAILURE;
	}
	int N_pts = d0->dataPointColumns;
	int cols = d0->xyzDim[1];
	int rows = d0->xyzDim[2];
	int slices = d0->xyzDim[3];
	if (N_pts <= 0 || cols < 1 || rows < 1 || slices < 1) {
		printError("MRSI: unexpected dims (cols=%d rows=%d slices=%d N_pts=%d)\n",
				   cols, rows, slices, N_pts);
		return EXIT_FAILURE;
	}
	// Audit round-6 HIGH 3: refuse any per-axis dim above the NIfTI-1 int16
	// limit BEFORE the (size_t)cols*rows*slices*N_pts multiplication, so a
	// pathological input can't wrap the allocation size and silently pass
	// the post-malloc byte-count check.
	if (cols > 32767 || rows > 32767 || slices > 32767 || N_pts > 32767) {
		printError("MRSI: per-axis dim exceeds NIfTI-1 limit (cols=%d rows=%d slices=%d N_pts=%d)\n",
				   cols, rows, slices, N_pts);
		return EXIT_FAILURE;
	}
	size_t total_samples = (size_t)cols * (size_t)rows * (size_t)slices * (size_t)N_pts;
	size_t total_bytes = total_samples * 2 * sizeof(float);
	// Philips appends a water-reference CSI of the same size when WaterReferencedPhaseCorrection is YES (spec2nii's rule); otherwise, e.g. 2 dynamics, the payload stays refused
	*nParts = ((d0->manufacturer == kMANUFACTURER_PHILIPS) && d0->isWaterReferenced && ((size_t)d0->imageBytes == 2 * total_bytes)) ? 2 : 1;
	if ((size_t)d0->imageBytes != *nParts * total_bytes) {
		printError("MRSI: FID payload %zu B != expected %zu B (%dx%dx%dx%d complex64)\n",
				   (size_t)d0->imageBytes, total_bytes, cols, rows, slices, N_pts);
		return EXIT_FAILURE;
	}
	// Read the raw FID block (DICOM byte order).
	float *raw = (float *)malloc(total_bytes);
	if (raw == NULL)
		return EXIT_FAILURE;
	FILE *fp = fopen(nameList->str[dcmSort[0].indx], "rb");
	if (fp == NULL) {
		free(raw);
		return EXIT_FAILURE;
	}
	if (fseek(fp, (long)(d0->imageStart + part * total_bytes), SEEK_SET) != 0) {
		fclose(fp);
		free(raw);
		return EXIT_FAILURE;
	}
	if (fread(raw, 1, total_bytes, fp) != total_bytes) {
		fclose(fp);
		free(raw);
		printError("MRSI: FID short read\n");
		return EXIT_FAILURE;
	}
	fclose(fp);
	// Audit round-6 HIGH 4: byte-swap explicit-VR big-endian payloads to
	// host order before phase conversion / transpose. SVS writer does the
	// same just above its phase block (~11922). Rare in practice but BIDS
	// validity requires it when the source is.
	if (!d0->isLittleEndian) {
		nifti_swap_4bytes(total_samples * 2, raw);
	}
	// Phase convention: spec2nii dispatches by SOPClassUID. Enhanced MR
	// Spectroscopy Storage (1.2.840.10008.5.1.4.1.1.4.2) -> process_siemens_csi_xa
	// negates imag. Classic CSA Non-Image (1.3.12.2.1107.5.9.1) ->
	// process_siemens_csi_vx does NOT negate (dicomfunctions.py:406). dcm2niix's
	// proxy: Enhanced SOP sets mrsAcqType (PLANE/VOLUME/ROW from public (0018,
	// 9200)); classic SOP has no such public tag so mrsAcqType remains
	// kMRSAcqNone, and the dispatch above admitted the file via the
	// hasSpatialGridForMrsi branch. Only negate on the Enhanced/XA arm.
	//
	// Zero canonicalization: trailing zero-padded spectral samples in the
	// DICOM source can have imag=-0.0 (0x80000000); spec2nii's
	// `specData[0::2] - 1j * specData[1::2]` expression returns +0.0 for both
	// +0.0 and -0.0 raw bytes (numpy collapses the sign on complex64 store).
	// The SVS-path guard `if (imag != 0.0f) imag = -imag;` accidentally
	// preserves -0.0 because both ±0.0 compare equal to 0.0f. For MRSI's
	// frequent zero-padded tails that diverges by ~5% of total bytes vs
	// spec2nii. `-x + 0.0f` canonicalises -0.0 to +0.0 per IEEE 754. The
	// classic (no-negate) arm also needs zero canonicalization for
	// consistency, applied below as `0.0f + raw[2*i+1]` (no negation).
	if (d0->manufacturer == kMANUFACTURER_SIEMENS) {
		if (d0->mrsAcqType != kMRSAcqNone) {
			// Enhanced XA path: negate + canonicalize.
			for (size_t i = 0; i < total_samples; i++) {
				raw[2 * i + 1] = -raw[2 * i + 1] + 0.0f;
			}
		} else {
			// Classic VB/VE path: no negation but still canonicalize -0.0 -> +0.0.
			for (size_t i = 0; i < total_samples; i++) {
				raw[2 * i + 1] = raw[2 * i + 1] + 0.0f;
			}
		}
	}
	// Transpose: byte layout in (5600,0020) differs by vendor.
	//   Siemens: (slices, rows, cols, spec) C-order — spec varies fastest,
	//     then col, then row, then slice. Permute to NIfTI Fortran-order
	//     (cols, rows, slices, spec): new[c,r,s,p] = raw[s,r,c,p].
	//   UIH: (cols, rows, frames, spec) C-order, then spec2nii applies
	//     swapaxes(0,1) yielding NIfTI shape (rows, cols, frames, spec).
	//     We write the same shape to match FID byte parity.
	// Each element is complex64 = 8 bytes.
	float *fid = (float *)malloc(total_bytes);
	if (fid == NULL) {
		free(raw);
		return EXIT_FAILURE;
	}
	if (d0->manufacturer == kMANUFACTURER_UIH) {
		// UIH: DICOM (cols, rows, frames, spec) -> NIfTI Fortran (rows, cols,
		// frames, spec). new[r,c,f,p] = raw[c,r,f,p].
		for (int c = 0; c < cols; c++) {
			for (int r = 0; r < rows; r++) {
				for (int f = 0; f < slices; f++) {
					for (int p = 0; p < N_pts; p++) {
						size_t src = (((size_t)c * rows + r) * slices + f) * N_pts + p;
						size_t dst = (((size_t)p * slices + f) * cols + c) * rows + r;
						fid[2 * dst] = raw[2 * src];
						fid[2 * dst + 1] = raw[2 * src + 1];
					}
				}
			}
		}
	} else {
		// Siemens / generic Enhanced MRSI.
		for (int s = 0; s < slices; s++) {
			for (int r = 0; r < rows; r++) {
				for (int c = 0; c < cols; c++) {
					for (int p = 0; p < N_pts; p++) {
						size_t src = (((size_t)s * rows + r) * cols + c) * N_pts + p;
						size_t dst = (((size_t)p * slices + s) * rows + r) * cols + c;
						fid[2 * dst] = raw[2 * src];
						fid[2 * dst + 1] = raw[2 * src + 1];
					}
				}
			}
		}
	}
	free(raw);
	// Build NIfTI-1 header. MRSI 4D base. dim[1..3] axis convention is per-
	// vendor and MUST match the payload byte order written above:
	//   Siemens transpose writes dst with `c` innermost  → dim[1]=cols, dim[2]=rows.
	//   UIH transpose writes dst with `r` innermost      → dim[1]=rows, dim[2]=cols.
	// The UIH layout matches spec2nii's `swapaxes(0,1)` on the (Cols,Rows,Frames,Spec)
	// reshape (uih.py:223+226), giving NIfTI shape (Rows,Cols,Frames,Spec). Audit
	// 2026-06-11 H2: pre-fix the UIH branch wrote dim[1]=cols/dim[2]=rows here,
	// which silently agreed with the rows-fastest payload only for square grids
	// (the 16×16 / 8×8×8 spec2nii_test_data corpus). Non-square synthetics
	// (e.g. Rows=8, Cols=16) showed dcm2niix shape (16,8,...) vs spec2nii (8,16,
	// ...); voxel lookups wrapped across the wrong axis.
	struct nifti_1_header hdr;
	memset(&hdr, 0, sizeof(hdr));
	hdr.sizeof_hdr = 348;
	memcpy(hdr.magic, "n+1\0", 4);
	hdr.datatype = DT_COMPLEX64;
	hdr.bitpix = 64;
	hdr.dim[0] = 4;
	if (d0->manufacturer == kMANUFACTURER_UIH) {
		hdr.dim[1] = (short)rows;
		hdr.dim[2] = (short)cols;
	} else {
		hdr.dim[1] = (short)cols;
		hdr.dim[2] = (short)rows;
	}
	hdr.dim[3] = (short)slices;
	hdr.dim[4] = (short)N_pts;
	hdr.dim[5] = 1;
	hdr.dim[6] = 1;
	hdr.dim[7] = 1;
	// pixdim[0] = qfac: +1 if the slice axis follows the right-hand cross of
	// IOP rows, -1 if it's reversed. UIH MRSI reverses (see negation in the
	// affine build below); Siemens MRSI follows the cross.
	hdr.pixdim[0] = (d0->manufacturer == kMANUFACTURER_UIH) ? -1.0f : 1.0f;
	// MRSI pixdim: Siemens swaps PixelSpacing[0]<->[1] per spec2nii line 90
	// (matches the m_ij swap below). UIH uses raw `voxel_sizes` order.
	if (d0->manufacturer == kMANUFACTURER_SIEMENS) {
		hdr.pixdim[1] = (float)d0->xyzMM[2];
		hdr.pixdim[2] = (float)d0->xyzMM[1];
	} else {
		hdr.pixdim[1] = (float)d0->xyzMM[1];
		hdr.pixdim[2] = (float)d0->xyzMM[2];
	}
	hdr.pixdim[3] = (float)d0->zThick;
	double mrsSpectralWidth = mrsSpectralWidthHz(d0);
	hdr.pixdim[4] = (mrsSpectralWidth > 0.0) ? (float)(1.0 / mrsSpectralWidth) : 1.0f;
	hdr.pixdim[5] = 1.0f;
	hdr.pixdim[6] = 1.0f;
	hdr.pixdim[7] = 1.0f;
	hdr.xyzt_units = NIFTI_UNITS_MM | NIFTI_UNITS_SEC;
	hdr.vox_offset = 352.0f;
	hdr.scl_slope = 1.0f;
	// Affine: spec2nii uses dcm_to_nifti_orientation with half_shift=False for
	// XA Enhanced CSI (Siemens) and half_shift=True for UIH MRSI. IOP rows in
	// d0->orient[1..6]; third axis = cross product. Scale each axis by its
	// corresponding xyzMM; LPS -> RAS sign flip on the first two rows.
	double rx0 = d0->orient[1], rx1 = d0->orient[2], rx2 = d0->orient[3];
	double ry0 = d0->orient[4], ry1 = d0->orient[5], ry2 = d0->orient[6];
	// UIH MRSI: same direction-×-VoxelSize IOP encoding as UIH SVS — the IOP
	// rows have non-unit magnitude (== PixelSpacing). Normalize before the
	// m_ij scaling so xyzMM isn't double-counted. F2 follow-up for the
	// MRSI path.
	if (d0->manufacturer == kMANUFACTURER_UIH) {
		double r1n = sqrt(rx0 * rx0 + rx1 * rx1 + rx2 * rx2);
		double r2n = sqrt(ry0 * ry0 + ry1 * ry1 + ry2 * ry2);
		if (r1n > 1.001) { rx0 /= r1n; rx1 /= r1n; rx2 /= r1n; }
		if (r2n > 1.001) { ry0 /= r2n; ry1 /= r2n; ry2 /= r2n; }
	}
	double rz0 = rx1 * ry2 - rx2 * ry1;
	double rz1 = rx2 * ry0 - rx0 * ry2;
	double rz2 = rx0 * ry1 - rx1 * ry0;
	// UIH MRSI uses qfac=-1 (slice axis points OPPOSITE to the IOP cross
	// product), encoded in spec2nii via dcm_to_nifti_orientation's pixdim[0]
	// = -1 output. Mirror by negating the cross-product result on the UIH
	// MRSI branch; we also set pixdim[0]=-1 below for parity.
	if (d0->manufacturer == kMANUFACTURER_UIH) {
		rz0 = -rz0; rz1 = -rz1; rz2 = -rz2;
	}
	// Siemens MRSI: apply spec2nii's PixelSpacing[0]<->[1] swap (line 90
	// orientationFuncs.py — `xyzMM[1], xyzMM[0] = xyzMM[0], xyzMM[1]`). For
	// non-square pixels (e.g. VB 3D CSI 11.25x9.375) this is required for
	// sform parity; for square pixels it's a no-op. UIH's own MRSI path in
	// spec2nii (uih.py:231) reads `voxel_sizes` directly without this swap,
	// so we only swap for Siemens here.
	double px, py;
	if (d0->manufacturer == kMANUFACTURER_SIEMENS) {
		px = d0->xyzMM[2];
		py = d0->xyzMM[1];
	} else {
		px = d0->xyzMM[1];
		py = d0->xyzMM[2];
	}
	double pz = d0->zThick;
	double m00 = rx0 * px, m01 = ry0 * py, m02 = rz0 * pz;
	double m10 = rx1 * px, m11 = ry1 * py, m12 = rz1 * pz;
	double m20 = rx2 * px, m21 = ry2 * py, m22 = rz2 * pz;
	double tx = d0->patientPosition[1];
	double ty = d0->patientPosition[2];
	double tz = d0->patientPosition[3];
	// Classic Siemens MRSI: dcm2niix's CSA reader populates patientPosition
	// from CSA VoiPosition (the SVS-path source-of-truth = grid center for
	// MRSI). spec2nii reads CSA ImagePositionPatient instead (the first-
	// voxel corner). The two are related by an axis-aligned shift along
	// the row/col/slice directions, computed here in patient LPS coords:
	//   IPP = VoiCenter
	//          - (cols/2)*PxlSp[0]*row1_dir
	//          - (rows/2)*PxlSp[1]*row2_dir
	//          - ((slices-1)/2)*SliceThickness*slice_normal
	// Empirical for the sm_classic / csi_se_3D / F3T_voi_in_mrsi corpus.
	// Note x/y use cols/2 (whole half-grid) while z uses (slices-1)/2 —
	// the DICOM IPP convention is first-voxel-center, so the grid corner
	// is `cols/2 - 0.5` half-pixels from grid center; for the slice axis,
	// VoiPosition is at the middle slice's center, not the geometric
	// center of the whole slab.
	if (d0->manufacturer == kMANUFACTURER_SIEMENS &&
		d0->mrsAcqType == kMRSAcqNone) {
		double rxn = sqrt(rx0 * rx0 + rx1 * rx1 + rx2 * rx2);
		double ryn = sqrt(ry0 * ry0 + ry1 * ry1 + ry2 * ry2);
		double r1x = (rxn > 0.0) ? rx0 / rxn : 0.0;
		double r1y = (rxn > 0.0) ? rx1 / rxn : 0.0;
		double r1z = (rxn > 0.0) ? rx2 / rxn : 0.0;
		double r2x = (ryn > 0.0) ? ry0 / ryn : 0.0;
		double r2y = (ryn > 0.0) ? ry1 / ryn : 0.0;
		double r2z = (ryn > 0.0) ? ry2 / ryn : 0.0;
		double snx = r1y * r2z - r1z * r2y;
		double sny = r1z * r2x - r1x * r2z;
		double snz = r1x * r2y - r1y * r2x;
		double dx = -(double)(cols / 2) * px;
		double dy = -(double)(rows / 2) * py;
		double dz = -(double)((slices - 1)) * 0.5 * pz;
		tx += dx * r1x + dy * r2x + dz * snx;
		ty += dx * r1y + dy * r2y + dz * sny;
		tz += dx * r1z + dy * r2z + dz * snz;
	}
	// MRSI half-voxel shift per spec2nii:
	//  - Classic Siemens VB/VE (process_siemens_csi_vx): half_shift=True →
	//    `[0.5, 0.5, 0] @ Q44.T` on positions.
	//  - Siemens Enhanced XA (process_siemens_csi_xa): half_shift=False (no
	//    shift) — already covered by sx=sy=sz=0 default.
	//  - UIH: half_shift=True PLUS extra `[0, 0, 0.5] @ Q44.T` on z
	//    (uih.py:247), combined `[0.5, 0.5, 0.5] @ Q44.T`.
	double sx = 0.0, sy = 0.0, sz = 0.0;
	if (d0->manufacturer == kMANUFACTURER_UIH) {
		sx = -0.5 * (m00 + m01 + m02);
		sy = -0.5 * (m10 + m11 + m12);
		sz = 0.5 * (m20 + m21 + m22);
	} else if (d0->manufacturer == kMANUFACTURER_SIEMENS &&
			   d0->mrsAcqType == kMRSAcqNone) {
		// Classic Siemens VB/VE MRSI: spec2nii applies `[0.5, 0.5, 0] @ Q44.T`
		// across ALL three position components. For axis-aligned scans
		// (sm_classic identity IOP) the z component falls out because
		// Q44[2,0]=Q44[2,1]=0; but for rotated VB/VE 3D CSI (e.g.
		// csi_se_3D_C>S23.5>T20.3) the rotated IOP makes Q44[2,0] and
		// Q44[2,1] nonzero, so the slice-axis translation picks up a
		// real -0.5*(m20+m21) contribution. Mirror that here.
		sx = -0.5 * (m00 + m01);
		sy = -0.5 * (m10 + m11);
		sz = 0.5 * (m20 + m21);
	}
	bool geomValid = !isnan(rx0) && !isnan(ry0) && !isinf(rx0) && !isinf(ry0) &&
					 (px > 0.0) && (py > 0.0) && (pz > 0.0) &&
					 (fabs(rx0) + fabs(rx1) + fabs(rx2) > 0.001) &&
					 (fabs(ry0) + fabs(ry1) + fabs(ry2) > 0.001);
	if (geomValid) {
		hdr.srow_x[0] = (float)(-m00);
		hdr.srow_x[1] = (float)(-m01);
		hdr.srow_x[2] = (float)(-m02);
		hdr.srow_x[3] = (float)(-tx + sx);
		hdr.srow_y[0] = (float)(-m10);
		hdr.srow_y[1] = (float)(-m11);
		hdr.srow_y[2] = (float)(-m12);
		hdr.srow_y[3] = (float)(-ty + sy);
		hdr.srow_z[0] = (float)m20;
		hdr.srow_z[1] = (float)m21;
		hdr.srow_z[2] = (float)m22;
		hdr.srow_z[3] = (float)(tz + sz);
		hdr.sform_code = NIFTI_XFORM_ALIGNED_ANAT;
	} else {
		printWarning("MRSI: spatial tags missing or invalid; emitting sform_code=0\n");
		hdr.sform_code = NIFTI_XFORM_UNKNOWN;
	}
	hdr.qform_code = NIFTI_XFORM_UNKNOWN;
	if (nii_ImgBytes(hdr) != total_bytes) {
		printError("MRSI: header byte count (%zu) != FID buffer (%zu); aborting\n",
				   nii_ImgBytes(hdr), total_bytes);
		free(fid);
		return EXIT_FAILURE;
	}
	// BIDS suffix _mrsi (BEP-MRS).
	strcpy(d0->CSA.bidsDataType, "mrs");
	strcpy(d0->CSA.bidsEntitySuffix, "_mrsi");
	// Audit round-6 HIGH 1: classic Siemens VB/VE MRSI arrives here with
	// mrsAcqType==kMRSAcqNone (no public (0018,9200) on the CSA Non-Image
	// SOP). Without correction, the sidecar block at nii_SaveBIDSX would
	// fall through to ScanningSequence: "Unlocalized MRS" and omit
	// MRSpectroscopyAcquisitionType — yielding `_mrsi` filename with
	// SVS/Unlocalized sidecar semantics. Derive from xyzDim instead so
	// the sidecar emission picks the right MRSI branch.
	if (d0->mrsAcqType == kMRSAcqNone) {
		if (d0->xyzDim[3] > 1)
			d0->mrsAcqType = kMRSAcqVolume;
		else if (d0->xyzDim[2] > 1)
			d0->mrsAcqType = kMRSAcqPlane;
		else if (d0->xyzDim[1] > 1)
			d0->mrsAcqType = kMRSAcqRow;
	}
	char refPath[2048] = "";
	char *outName = pathoutname;
	if (part == 0) {
		if (nii_createFilename(*d0, pathoutname, opts) == EXIT_FAILURE) {
			free(fid);
			return EXIT_FAILURE;
		}
		if (strlen(pathoutname) < 1) {
			free(fid);
			return EXIT_FAILURE;
		}
	} else {
		if (!mrsRefPath(pathoutname, "_mrsi", refPath, sizeof(refPath), opts)) {
			free(fid);
			return EXIT_SUCCESS; // warned; as for SVS the main file stands
		}
		outName = refPath;
		d0->isMrsRef = true; // sidecar WaterSuppressed=false
		strcpy(d0->CSA.bidsEntitySuffix, "_mrsref");
	}
	char *mrsExt = mrsHdrExtJson(*d0, hdr, dcmSort, nConvert, nameList, opts);
	int ret = nii_saveNII(outName, hdr, (unsigned char *)fid, opts, *d0, mrsExt);
	free(mrsExt);
	// Report the saved output (see mrsReportConvert: the MRS path bypasses
	// saveDcm2NiiCore's standard "Convert ..." line, so a warning above would
	// otherwise have no associated NIfTI).
	if (ret == EXIT_SUCCESS)
		mrsReportConvert(nConvert, outName, hdr);
	if (ret == EXIT_SUCCESS)
		mrsSaveBIDS(outName, d0, &opts, &hdr, nameList->str[dcmSort[0].indx]);
	if (part == 1) {
		d0->isMrsRef = false;
		strcpy(d0->CSA.bidsEntitySuffix, "_mrsi");
	}
	free(fid);
	return ret;
}

int saveDcm2NiiMRSI(int nConvert, struct TDCMsort dcmSort[],
					struct TDICOMdata dcmList[],
					struct TSearchList *nameList,
					struct TDCMopts opts) {
	char pathoutname[2048] = "";
	int nParts = 1;
	int ret = saveDcm2NiiMRSIPart(nConvert, dcmSort, dcmList, nameList, opts, 0, &nParts, pathoutname);
	if ((ret == EXIT_SUCCESS) && (nParts > 1)) {
		printMessage("MRSI: payload is 2x the CSI grid; writing the second half as the _mrsref water reference\n");
		ret = saveDcm2NiiMRSIPart(nConvert, dcmSort, dcmList, nameList, opts, 1, &nParts, pathoutname);
	}
	return ret;
}

// OR one BINARY frame (LSB-first bits, frames packed without padding) into its label slice.
// hits[prev] counts voxels this frame shares with label prev (hits[0]: new voxels); cnt counts segments per voxel, saturating at 2.
template <typename T>
static void segMergeFrame(const unsigned char *bits, size_t bit0, size_t nxy, T s, T *lbl, unsigned char *cnt, uint32_t *hits) {
	for (size_t i = 0; i < nxy; i++) {
		size_t b = bit0 + i;
		unsigned char v = (bits[b >> 3] >> (b & 7)) & 1;
		T prev = lbl[i];
		hits[prev] += v;
		cnt[i] += v & (cnt[i] < 2); // saturate: none, one or many
		lbl[i] = v ? s : prev;
	}
}

template <typename T>
static void segMerge(const unsigned char *bits, const struct TSEG *seg, const int *frameSlice, size_t nxy, int maxSeg, T *lbl, unsigned char *cnt, uint32_t *hits, uint32_t *pairs) {
	for (int f = 0; f < seg->nFrame; f++) {
		int s = seg->frameSeg[f];
		memset(hits, 0, (maxSeg + 1) * sizeof(uint32_t));
		segMergeFrame<T>(bits, (size_t)f * nxy, nxy, (T)s, lbl + frameSlice[f] * nxy, cnt + frameSlice[f] * nxy, hits);
		if (pairs)
			for (int j = 1; j <= maxSeg; j++)
				pairs[j * (maxSeg + 1) + s] += hits[j];
	}
}

// true if every frame lies within 0.1 slice of a grid point mmMin + k*dz
static bool segFitsGrid(const double *mm, int n, double mmMin, double dz) {
	if (!(dz > 0.0))
		return false;
	for (int f = 0; f < n; f++) {
		double k = (mm[f] - mmMin) / dz;
		if (fabs(k - round(k)) > 0.1)
			return false;
	}
	return true;
}

static int cmpDouble(const void *a, const void *b) {
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

// DICOM SEG (BINARY or LABELMAP) -> one 3D label NIfTI (voxel = segment number) on a regular grid spanning the frames' positions,
// plus the BIDS sidecar with a "Segments" table. Overlapping BINARY segments are reported and rejected (no 4D output yet).
// A LABELMAP frame already holds segment numbers (8 or 16 bit), one frame per position.
static int saveDcm2NiiSEG(int nConvert, struct TDCMsort dcmSort[], struct TDICOMdata dcmList[], struct TSearchList *nameList, struct TDCMopts opts, struct TDTI4D *dti4D) {
	struct TDICOMdata *d = &dcmList[dcmSort[0].indx];
	char *fname = nameList->str[dcmSort[0].indx];
	if (nConvert > 1)
		printWarning("SEG series has %d instances: converting only %s\n", nConvert, fname);
	struct TSEG *seg = (struct TSEG *)calloc(1, sizeof(struct TSEG));
	if (seg == NULL)
		return EXIT_FAILURE;
	for (int k = 0; k < 3; k++)
		seg->sharedPos[k] = NAN;
	for (int f = 0; f < kMaxSlice2D; f++)
		for (int k = 0; k < 3; k++)
			seg->framePos[f][k] = NAN;
	struct TDCMprefs prefs;
	opts2Prefs(&opts, &prefs);
	prefs.seg = seg;
	struct TDICOMdata dSeg = readDICOMx(fname, &prefs, dti4D); // second pass collects the per-frame SEG data
	free_TDICOMdata_deID_CS(&dSeg);
	int ret = EXIT_FAILURE;
	int nFrame = d->xyzDim[3] * d->xyzDim[4]; // NumberOfFrames
	unsigned char *bits = NULL, *cnt = NULL, *img = NULL;
	int *frameSlice = NULL;
	double *mm = NULL;
	uint32_t *hits = NULL, *pairs = NULL;
	size_t nxy = (size_t)d->xyzDim[1] * d->xyzDim[2];
	int maxSeg = 0, nSlice = 1, iMin = 0, iMax = 0;
	double mmMin = INFINITY, mmMax = -INFINITY, dz = d->xyzMM[3]; // declared spacing
	double n[3] = {d->orient[2] * d->orient[6] - d->orient[3] * d->orient[5], d->orient[3] * d->orient[4] - d->orient[1] * d->orient[6], d->orient[1] * d->orient[5] - d->orient[2] * d->orient[4]};
	double nLen = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	bool isLabelMap = strcmp(seg->type, "LABELMAP") == 0;
	if ((!isLabelMap) && (strcmp(seg->type, "BINARY") != 0)) {
		printError("DICOM SEG SegmentationType '%s' not supported (only BINARY and LABELMAP): %s\n", seg->type, fname);
		goto segExit;
	}
	if ((d->bitsAllocated != (isLabelMap ? d->bitsAllocated : 1)) || (isLabelMap && (d->bitsAllocated != 8) && (d->bitsAllocated != 16)) || (d->compressionScheme != kCompressNone) || (d->samplesPerPixel != 1)) {
		printError("DICOM SEG must be 1-bit BINARY or 8/16-bit LABELMAP without JPEG or RLE compression (bits %d): %s\n", d->bitsAllocated, fname);
		goto segExit;
	}
	if (!d->isValid) { // e.g. per-frame orientation varies (issue 894); -s y does not filter these
		printError("DICOM SEG not converted (invalid or orientation varies): %s\n", fname);
		goto segExit;
	}
	if ((nFrame < 1) || (nFrame > kMaxSlice2D) || (seg->nFrame != nFrame) || !(nLen > 0.0)) {
		printError("DICOM SEG has %d frames but %d per-frame functional groups (or no orientation): %s\n", nFrame, seg->nFrame, fname);
		goto segExit;
	}
	if ((uint64_t)nFrame * nxy * (isLabelMap ? d->bitsAllocated / 8 : 1) > SIZE_MAX) { // bit or byte offsets wrap with a 32-bit size_t (WASM)
		printError("DICOM SEG too large for this build: %s\n", fname);
		goto segExit;
	}
	for (int k = 0; k < 3; k++)
		n[k] /= nLen;
	mm = (double *)malloc(nFrame * sizeof(double));
	frameSlice = (int *)malloc(nFrame * sizeof(int));
	for (int f = 0; f < nFrame; f++) { // resolve shared-group defaults, then project onto the unit slice normal
		if (seg->frameSeg[f] == 0)
			seg->frameSeg[f] = seg->sharedSeg;
		if (isnan(seg->framePos[f][0]))
			for (int k = 0; k < 3; k++)
				seg->framePos[f][k] = seg->sharedPos[k];
		if (((seg->frameSeg[f] == 0) && !isLabelMap) || isnan(seg->framePos[f][0])) {
			printError("DICOM SEG frame %d lacks ReferencedSegmentNumber or ImagePositionPatient: %s\n", f + 1, fname);
			goto segExit;
		}
		mm[f] = n[0] * seg->framePos[f][0] + n[1] * seg->framePos[f][1] + n[2] * seg->framePos[f][2];
		if (mm[f] < mmMin) {
			mmMin = mm[f];
			iMin = f;
		}
		if (mm[f] > mmMax) {
			mmMax = mm[f];
			iMax = f;
		}
		if (seg->frameSeg[f] > maxSeg)
			maxSeg = seg->frameSeg[f];
	}
	if (isLabelMap)
		for (int i = 0; i < seg->nItem; i++)
			if (seg->item[i].num > maxSeg)
				maxSeg = seg->item[i].num;
	if (!segFitsGrid(mm, nFrame, mmMin, dz)) { // declared spacing inconsistent: smallest gap between distinct positions
		double *sorted = (double *)malloc(nFrame * sizeof(double));
		memcpy(sorted, mm, nFrame * sizeof(double));
		qsort(sorted, nFrame, sizeof(double), cmpDouble);
		dz = INFINITY;
		for (int f = 1; f < nFrame; f++)
			if ((sorted[f] - sorted[f - 1] > 0.01) && (sorted[f] - sorted[f - 1] < dz))
				dz = sorted[f] - sorted[f - 1];
		free(sorted);
		if (!isfinite(dz))
			dz = (d->xyzMM[3] > 0.0) ? d->xyzMM[3] : 1.0; // single position
	}
	nSlice = (int)round((mmMax - mmMin) / dz) + 1;
	if ((!segFitsGrid(mm, nFrame, mmMin, dz)) || (nSlice > kMaxSlice2D)) {
		printError("DICOM SEG frame positions do not form a regular grid (spacing %gmm): %s\n", dz, fname);
		goto segExit;
	}
	for (int f = 0; f < nFrame; f++) {
		frameSlice[f] = (int)round((mm[f] - mmMin) / dz);
		double r2 = 0.0; // squared distance from the slice normal through the first slice
		for (int k = 0; k < 3; k++) {
			double off = seg->framePos[f][k] - seg->framePos[iMin][k];
			double res = off - (mm[f] - mmMin) * n[k];
			r2 += res * res;
		}
		if (sqrt(r2) > 0.1 * fmin(d->xyzMM[1], d->xyzMM[2])) {
			printError("DICOM SEG frame %d is shifted %gmm in-plane from the grid: %s\n", f + 1, sqrt(r2), fname);
			goto segExit;
		}
	}
	{
		size_t nBytes = isLabelMap ? (size_t)nFrame * nxy * (d->bitsAllocated / 8) : (size_t)(((uint64_t)nFrame * nxy + 7) >> 3);
		bits = (unsigned char *)malloc(nBytes);
		if (isEncapsulatedNative(d->transferSyntax)) {
			if (!nii_readEncapsulatedNative(fname, d, (uint64_t)nxy * d->bitsAllocated, nFrame, bits))
				goto segExit;
		} else {
			FILE *fp = fopen(fname, "rb");
			size_t nRead = 0;
			if (fp) {
				fseek(fp, d->imageStart, SEEK_SET);
				nRead = fread(bits, 1, nBytes, fp);
				fclose(fp);
			}
			if (nRead != nBytes) {
				printError("Unable to read %zu bytes of SEG pixel data: %s\n", nBytes, fname);
				goto segExit;
			}
		}
	}
	if (isLabelMap) { // frames are label planes: place each on its slice
		size_t nVox = nxy * nSlice, frameBytes = nxy * (d->bitsAllocated / 8);
		img = (unsigned char *)calloc(nVox, d->bitsAllocated / 8);
		cnt = (unsigned char *)calloc(nSlice, 1);
		for (int f = 0; f < nFrame; f++) {
			if (cnt[frameSlice[f]]++) {
				printError("DICOM SEG LABELMAP has two frames at slice %d: %s\n", frameSlice[f] + 1, fname);
				goto segExit;
			}
			memcpy(img + frameSlice[f] * frameBytes, bits + f * frameBytes, frameBytes);
		}
		if (nSlice > nFrame) { // planes without a frame take PixelPaddingValue; without one, 0 must not be a segment
			if (isnan(d->pixelPaddingValue))
				for (int i = 0; i < seg->nItem; i++)
					if (seg->item[i].num == 0) {
						printError("DICOM SEG LABELMAP has missing planes, a segment numbered 0 and no PixelPaddingValue: %s\n", fname);
						goto segExit;
					}
			int pad = isnan(d->pixelPaddingValue) ? 0 : (int)d->pixelPaddingValue;
			for (int z = 0; z < nSlice; z++)
				if (!cnt[z]) {
					if (d->bitsAllocated == 8)
						memset(img + z * frameBytes, pad & 255, frameBytes);
					else
						for (size_t v = 0; v < nxy; v++)
							((uint16_t *)(img + z * frameBytes))[v] = (uint16_t)pad;
				}
		}
		printMessage("SEG LABELMAP %d segments (max number %d), %d frames -> %dx%dx%d grid\n", seg->nItem, maxSeg, nFrame, d->xyzDim[1], d->xyzDim[2], nSlice);
		d->xyzDim[3] = nSlice;
		d->xyzDim[4] = 1;
		d->xyzMM[3] = dz;
		d->bitsStored = d->bitsAllocated;
		d->isSigned = false;
		d->intenScale = 1.0;
		d->intenIntercept = 0.0;
	} else {
		size_t nVox = nxy * nSlice;
		int bpp = (maxSeg > 255) ? 2 : 1;
		img = (unsigned char *)calloc(nVox, bpp);
		cnt = (unsigned char *)calloc(nVox, 1);
		hits = (uint32_t *)malloc((maxSeg + 1) * sizeof(uint32_t));
		if (maxSeg <= 255) // ponytail: no pair table for uint16 labels
			pairs = (uint32_t *)calloc((maxSeg + 1) * (maxSeg + 1), sizeof(uint32_t));
		if (bpp == 1)
			segMerge<uint8_t>(bits, seg, frameSlice, nxy, maxSeg, img, cnt, hits, pairs);
		else
			segMerge<uint16_t>(bits, seg, frameSlice, nxy, maxSeg, (uint16_t *)img, cnt, hits, pairs);
		size_t nOverlap = 0, nLabeled = 0;
		for (size_t i = 0; i < nVox; i++) {
			nOverlap += (cnt[i] > 1);
			nLabeled += (cnt[i] > 0);
		}
		printMessage("SEG %d segments (max number %d), %d frames -> %dx%dx%d grid, %zu labeled voxels, %zu in more than one segment\n", seg->nItem, maxSeg, nFrame, d->xyzDim[1], d->xyzDim[2], nSlice, nLabeled, nOverlap);
		if (nOverlap > 0) {
			if (pairs)
				for (int a = 1; a <= maxSeg; a++)
					for (int b = 1; b <= maxSeg; b++)
						if (pairs[a * (maxSeg + 1) + b])
							printMessage(" SEG overlap segment %d and %d: %u voxels\n", a, b, pairs[a * (maxSeg + 1) + b]);
			printError("DICOM SEG segments overlap (%zu voxels): a 3D label volume would lose segments, not converted: %s\n", nOverlap, fname);
			goto segExit;
		}
		// geometry for the standard header path: slice 0 at the lowest position along the normal
		d->xyzDim[3] = nSlice;
		d->xyzDim[4] = 1;
		d->xyzMM[3] = dz;
		d->bitsAllocated = d->bitsStored = 8 * bpp;
		d->isSigned = false;
		d->intenScale = 1.0;
		d->intenIntercept = 0.0;
	}
	{
		for (int k = 0; k < 3; k++) {
			d->patientPosition[k + 1] = seg->framePos[iMin][k];
			d->patientPositionLast[k + 1] = seg->framePos[iMax][k];
		}
		struct nifti_1_header hdr;
		if (headerDcm2Nii(*d, &hdr, false) == EXIT_FAILURE)
			goto segExit;
		hdr.intent_code = NIFTI_INTENT_LABEL;
		hdr.cal_min = 0;
		hdr.cal_max = maxSeg;
		if (headerDcm2Nii2(*d, *d, &hdr, opts.isVerbose) < 0) // d2 = d: verify_slice_dir falls back to patientPositionLast
			img = nii_flipZ(img, &hdr);
		if (opts.isFlipY)
			img = nii_flipY(img, &hdr);
		char pathoutname[2048] = "";
		if ((nii_createFilename(*d, pathoutname, opts) == EXIT_FAILURE) || (strlen(pathoutname) < 1))
			goto segExit;
		if (!opts.isOnlyBIDS) {
			if (nii_saveNII(pathoutname, hdr, img, opts, *d) != EXIT_SUCCESS)
				goto segExit;
			printMessage("Convert 1 DICOM as %s (%dx%dx%dx%d)\n", pathoutname, hdr.dim[1], hdr.dim[2], hdr.dim[3], hdr.dim[4]);
		}
		initTDTI4D(dti4D); // the re-read left per-file state; the sidecar needs the "unset" sentinels
		ret = nii_SaveBIDSX(pathoutname, *d, opts, &hdr, fname, dti4D, seg);
	}
segExit:
	free(seg);
	free(bits);
	free(cnt);
	free(img);
	free(frameSlice);
	free(mm);
	free(hits);
	free(pairs);
	return ret;
}

int saveDcm2Nii(int nConvert, struct TDCMsort dcmSort[], struct TDICOMdata dcmList[], struct TSearchList *nameList, struct TDCMopts opts, struct TDTI4D *dti4D) {
	if (nConvert > 0 && dcmList[dcmSort[0].indx].modality == kMODALITY_RTDOSE && !dcmList[dcmSort[0].indx].isValid)
		return EXIT_FAILURE; // single-file mode also calls the writer for invalid headers
	// MRS dispatch: a series of MR Spectroscopy DICOMs uses its own pipeline
	// (FID extraction + complex-valued 5D output). The image-data branch
	// below assumes scalar pixel data and would mangle the FID.
	if ((nConvert > 0) && dcmList[dcmSort[0].indx].isMRS) {
		if (opts.numSeries == kSeriesListJSON)
			return seriesListJSONAppend(nConvert, dcmSort, dcmList, nameList, opts, -1);
		if ((opts.numSeries < 0) || ((opts.numSeries > 0) && !isSeriesSelected(&dcmList[dcmSort[0].indx], -1, opts))) // the MRS writer ignores -n
			return EXIT_SUCCESS;
		return saveDcm2NiiMRS(nConvert, dcmSort, dcmList, nameList, opts);
	}
	if ((nConvert > 0) && (dcmList[dcmSort[0].indx].modality == kMODALITY_SEG)) {
		if (opts.numSeries == kSeriesListJSON)
			return seriesListJSONAppend(nConvert, dcmSort, dcmList, nameList, opts, -1);
		if ((opts.numSeries < 0) || ((opts.numSeries > 0) && !isSeriesSelected(&dcmList[dcmSort[0].indx], -1, opts)) || opts.isIgnoreDerivedAnd2D)
			return EXIT_SUCCESS;
		return saveDcm2NiiSEG(nConvert, dcmSort, dcmList, nameList, opts, dti4D);
	}
#ifdef USING_DCM2NIIXFSWRAPPER
	memset(&mrifsStruct, 0, sizeof(mrifsStruct));

	int indx0 = dcmSort[0].indx;

	int len_dicomfile = strlen(nameList->str[indx0]);
	mrifsStruct.dicomfile = (char *)malloc(len_dicomfile + 1);
	memset(mrifsStruct.dicomfile, 0, len_dicomfile + 1);
	memcpy(mrifsStruct.dicomfile, nameList->str[indx0], len_dicomfile);

	if (opts.isDumpNotConvert) {
		mrifsStruct.tdicomData = dcmList[indx0]; // first in sorted list dcmSort
		// dcmList owns deID_CS[]; null the shallow copy. Issue #877.
		mrifsStruct.tdicomData.deID_CS = NULL;
		mrifsStruct.tdicomData.deID_CS_n = 0;
		mrifsStruct.tdicomData.isMrsRef = false; // see retention notes at ~line 10567 (audit H2)
		mrifsStruct.dicomlst = new char *[nConvert];
		mrifsStruct.nDcm = nConvert;

		// retrieve pulseSequenceDetails (tSequenceFileName)
		struct TDICOMdata *d = &(mrifsStruct.tdicomData);
		strcpy(mrifsStruct.pulseSequenceDetails, "");
		if ((d->manufacturer == kMANUFACTURER_SIEMENS) && (d->CSA.SeriesHeader_offset > 0) && (d->CSA.SeriesHeader_length > 0)) {
			float shimSetting[8];
			char protocolName[kDICOMStrLarge], fmriExternalInfo[kDICOMStrLarge], coilID[kDICOMStrLarge], consistencyInfo[kDICOMStrLarge], coilElements[kDICOMStrLarge], pulseSequenceDetails[kDICOMStrLarge], wipMemBlock[kDICOMStrExtraLarge];
			TCsaAscii csaAscii;
			siemensCsaAscii(nameList->str[indx0], &csaAscii, d->CSA.SeriesHeader_offset, d->CSA.SeriesHeader_length, shimSetting, coilID, consistencyInfo, coilElements, pulseSequenceDetails, fmriExternalInfo, protocolName, wipMemBlock);
			if (strlen(pulseSequenceDetails) >= kDICOMStr)
				pulseSequenceDetails[kDICOMStr - 1] = 0;
			strcpy(mrifsStruct.pulseSequenceDetails, pulseSequenceDetails);
		}

		dcmListDump(nConvert, dcmSort, dcmList, nameList, opts);

		mrifsStruct_vector.push_back(mrifsStruct);
		// audit 2026-06-06 M5: transfer dicomfile/dicomlst ownership to the
		// vector entry; null the globals so nii_clrMrifsStruct() cannot
		// double-free.
		mrifsStruct.dicomfile = NULL;
		mrifsStruct.dicomlst = NULL;
		mrifsStruct.nDcm = 0;

		return 0;
	}
#endif
	// this wrapper does nothing if all the images share the same echo time and scale
	//  however, it segments images when these properties vary
	uint64_t indx = dcmSort[0].indx;
	if ((!dcmList[indx].isScaleOrTEVaries) || (dcmList[indx].xyzDim[4] < 2))
		return saveDcm2NiiCore(nConvert, dcmSort, dcmList, nameList, opts, dti4D, -1);
	if ((dcmList[indx].xyzDim[4]) && (dti4D->sliceOrder[0] < 0)) {
		printError("Unexpected error for image with varying echo time or intensity scaling\n");
		return EXIT_FAILURE;
	}
	if ((nConvert == 1) && (dcmList[indx].manufacturer == kMANUFACTURER_PHILIPS))
		printWarning("Philips enhanced DICOMs (hint: export as classic DICOM)\n");
	int ret = EXIT_SUCCESS;
	// check for repeated echoes - count unique number of echoes
	// code below checks for multi-echoes - not required if maxNumberOfEchoes reported in PARREC
	// issue867 use malloc, not "int echoNum[kMaxDTI4D];"
	// issue867 nVol is known and typically far smaller than kMaxDTI4D
	int nVol = dcmList[indx].xyzDim[4];
	int *echoNum = (int *)malloc(nVol * sizeof(int));
	int echo = 1;
	for (int i = 0; i < nVol; i++)
		echoNum[i] = 0;
	echoNum[0] = 1;
	for (int i = 1; i < nVol; i++) {
		for (int j = 0; j < i; j++)
			if (dti4D->TE[i] == dti4D->TE[j])
				echoNum[i] = echoNum[j];
		if (echoNum[i] == 0) {
			echo++;
			echoNum[i] = echo;
		}
	}
	if (echo > 1)
		dcmList[indx].isMultiEcho = true;
	// check for repeated volumes
	int series = 1;
	for (int i = 0; i < dcmList[indx].xyzDim[4]; i++)
		dti4D->gradDynVol[i] = 0;
	dti4D->gradDynVol[0] = 1;
	int dim3 = dcmList[indx].xyzDim[3]; // vol2slice(int vol, int dim3)
	for (int i = 1; i < dcmList[indx].xyzDim[4]; i++) {
		int iv = (i * dim3); // intenIntercept and intenScale can vary within a volume
		for (int j = 0; j < i; j++) {
			int jv = (j * dim3);
			if (((dcmList[indx].aslFlags != kASL_FLAG_NONE) || isSameFloatGE(dti4D->triggerDelayTime[i], dti4D->triggerDelayTime[j])) && (dti4D->intenIntercept[iv] == dti4D->intenIntercept[jv]) && (dti4D->intenScale[iv] == dti4D->intenScale[jv]) && (dti4D->isReal[i] == dti4D->isReal[j]) && (dti4D->isImaginary[i] == dti4D->isImaginary[j]) && (dti4D->isPhase[i] == dti4D->isPhase[j]) && (dti4D->dixonType[i] == dti4D->dixonType[j]) && (dti4D->pmChannel[i] == dti4D->pmChannel[j]) && (dti4D->isRealIsPhaseMapHz[i] == dti4D->isRealIsPhaseMapHz[j]) && (dti4D->TE[i] == dti4D->TE[j]))
				dti4D->gradDynVol[i] = dti4D->gradDynVol[j];
		}
		if (dti4D->gradDynVol[i] == 0) {
			series++;
			dti4D->gradDynVol[i] = series;
		}
	}
	// bvec/bval saved for each series (real, phase, magnitude, imaginary) https://github.com/rordenlab/dcm2niix/issues/219
	// issue867  Allocate memory for dti4Ds on the heap
	// issue867 TODO sizeof(TDTI4D) = 10mb, this could be reduced if elements reduced from kMaxDTI4D
	TDTI4D *dti4Ds = (TDTI4D *)malloc(sizeof(TDTI4D));
	if (dti4Ds == NULL) {
#ifdef USING_R
		Rf_error("Failed to allocate memory for dti4Ds");
#else
		perror("Failed to allocate memory for dti4Ds");
		exit(EXIT_FAILURE);
#endif
	}
	// Copy the content from the original dti4D into dti4Ds
	*dti4Ds = *dti4D;
	bool isHasDti = (dcmList[indx].CSA.numDti > 0);
	if ((isHasDti) && (dcmList[indx].CSA.numDti == dcmList[indx].xyzDim[4])) {
		int nDti = 0;
		for (int i = 0; i < dcmList[indx].xyzDim[4]; i++) {
			if (dti4D->gradDynVol[i] == 1) {
				dti4Ds->S[nDti].V[0] = dti4Ds->S[i].V[0];
				dti4Ds->S[nDti].V[1] = dti4Ds->S[i].V[1];
				dti4Ds->S[nDti].V[2] = dti4Ds->S[i].V[2];
				dti4Ds->S[nDti].V[3] = dti4Ds->S[i].V[3];
				nDti++;
			}
		}
		dcmList[indx].CSA.numDti = nDti;
	}
	// Save each series
	bool isScaleVariesEnh = dcmList[indx].isScaleVariesEnh; // issue363: any variation in any image
	float intenScale = dcmList[indx].intenScale;
	float intenIntercept = dcmList[indx].intenIntercept;
	float intenScalePhilips = dcmList[indx].intenScalePhilips;
	float RWVIntercept = dcmList[indx].RWVIntercept;
	float RWVScale = dcmList[indx].RWVScale;
	bool isRealIsPhaseMapHz = dcmList[indx].isRealIsPhaseMapHz; // file-level: BidsGuess files a B0 map's magnitude under fmap
	for (int s = 1; s <= series; s++) {
		// Reassign these values as saveDcm2NiiCore modifies them
		dcmList[indx].intenScale = intenScale;
		dcmList[indx].intenIntercept = intenIntercept;
		dcmList[indx].intenScalePhilips = intenScalePhilips;
		dcmList[indx].RWVIntercept = RWVIntercept;
		dcmList[indx].RWVScale = RWVScale;
		// Iterate through each volume
		for (int i = 0; i < dcmList[indx].xyzDim[4]; i++) {
			if (dti4D->gradDynVol[i] == s) {
				dcmList[indx].TE = dti4D->TE[i];
				dcmList[indx].TR = dti4D->TR[i];
				dcmList[indx].isHasPhase = dti4D->isPhase[i];
				dcmList[indx].isHasReal = dti4D->isReal[i];
				dcmList[indx].isHasImaginary = dti4D->isImaginary[i];
				dcmList[indx].dixonType = dti4D->dixonType[i];
				if (dti4D->pmChannel[i])
					strcpy(dcmList[indx].pmLabel, dti4D->pmLabel[dti4D->pmChannel[i]]);
				else
					dcmList[indx].pmLabel[0] = 0;
				dcmList[indx].isRealIsPhaseMapHz = dti4D->isReal[i] ? dti4D->isRealIsPhaseMapHz[i] : isRealIsPhaseMapHz; // issue 1038: only the B0 frame is Hz, not other Real echoes
				dcmList[indx].triggerDelayTime = dti4D->triggerDelayTime[i];
				dcmList[indx].isHasMagnitude = false;
				dcmList[indx].echoNum = echoNum[i];
				break;
			}
		}
		dcmList[indx].isScaleVariesEnh = false;
		if (isScaleVariesEnh) {
			int nz = 0;
			for (int i = 0; i < dcmList[indx].xyzDim[4]; i++) {
				if (dti4D->gradDynVol[i] == s) {
					for (int z = 0; z < dcmList[indx].xyzDim[3]; z++) {
						int ix = (i * dcmList[indx].xyzDim[3]) + z;
						dti4Ds->intenScale[nz] = dti4D->intenScale[ix];
						dti4Ds->intenIntercept[nz] = dti4D->intenIntercept[ix];
						dti4Ds->intenScalePhilips[nz] = dti4D->intenScalePhilips[ix];
						dti4Ds->RWVIntercept[nz] = dti4D->RWVIntercept[ix];
						dti4Ds->RWVScale[nz] = dti4D->RWVScale[ix];
						nz++;
					}
				}
			}
			for (int i = 0; i < nz; i++) {
				if (dti4Ds->intenIntercept[i] != dti4Ds->intenIntercept[0])
					dcmList[indx].isScaleVariesEnh = true;
				if (dti4Ds->intenScale[i] != dti4Ds->intenScale[0])
					dcmList[indx].isScaleVariesEnh = true;
				if (dti4Ds->intenScalePhilips[i] != dti4Ds->intenScalePhilips[0])
					dcmList[indx].isScaleVariesEnh = true;
			}

			dcmList[indx].intenScale = dti4Ds->intenScale[0];
			dcmList[indx].intenIntercept = dti4Ds->intenIntercept[0];
			dcmList[indx].intenScalePhilips = dti4Ds->intenScalePhilips[0];
			dcmList[indx].RWVIntercept = dti4Ds->RWVIntercept[0];
			dcmList[indx].RWVScale = dti4Ds->RWVScale[0];
		}
		if (s > 1)
			dcmList[indx].CSA.numDti = 0; // only save bvec for first type (magnitude)
		// Call the save function, passing the pointer to dti4Ds
		int ret2 = saveDcm2NiiCore(nConvert, dcmSort, dcmList, nameList, opts, dti4Ds, s);
		if (ret2 != EXIT_SUCCESS)
			ret = ret2;
	}
	// Free the heap-allocated memory
	free(dti4Ds);
	free(echoNum);
	return ret;
} // saveDcm2Nii()

void fillTDCMsort(struct TDCMsort &tdcmref, const uint64_t indx, const struct TDICOMdata &dcmdata) {
	// Copy the relevant parts of dcmdata to tdcmref.
	tdcmref.indx = indx;
	// printf("series/image %d %d\n", dcmdata.seriesNum, dcmdata.imageNum);
	tdcmref.img = ((uint64_t)dcmdata.seriesNum << 32) + dcmdata.imageNum;
	for (int i = 0; i < MAX_NUMBER_OF_DIMENSIONS; ++i)
		tdcmref.dimensionIndexValues[i] = dcmdata.dimensionIndexValues[i];
	// lines below added to cope with extreme anonymization
	//  https://github.com/rordenlab/dcm2niix/issues/211
	if (tdcmref.dimensionIndexValues[MAX_NUMBER_OF_DIMENSIONS - 1] != 0)
		return;
	// Since dimensionIndexValues are indexed from 1, 0 indicates unused
	//  we leverage this as a hail mary attempt to distinguish images with identical series and instance numbers
	// See Correction Number CP-1242:
	//  "Clarify in the description of dimension indices ... start from 1"
	//  0008,0032 stored as HHMMSS.FFFFFF, there are 86400000 ms per day
	//  dimensionIndexValues stored as uint32, so encode acquisition time in ms
	uint32_t h = trunc(dcmdata.acquisitionTime / 10000.0);
	double tm = dcmdata.acquisitionTime - (h * 10000.0);
	uint32_t m = trunc(tm / 100.0);
	tm = tm - (m * 100.0);
	uint32_t ms = round(tm * 1000);
	ms += (h * 3600000) + (m * 60000);
	// printf("HHMMSS.FFFF %.5f -> %d ms\n", dcmdata.acquisitionTime, ms);
	tdcmref.dimensionIndexValues[MAX_NUMBER_OF_DIMENSIONS - 1] = ms;
} // fillTDCMsort()

int compareTDCMsort(void const *item1, void const *item2) {
	// for quicksort http://blog.ablepear.com/2011/11/objective-c-tuesdays-sorting-arrays.html
	struct TDCMsort const *dcm1 = (const struct TDCMsort *)item1;
	struct TDCMsort const *dcm2 = (const struct TDCMsort *)item2;
	// to do: detect duplicates with SOPInstanceUID (0008,0018) - accurate but slow text comparison
	int retval = 0; // tie
	if (dcm1->img < dcm2->img)
		retval = -1;
	else if (dcm1->img > dcm2->img)
		retval = 1;
	// printf("%d %d\n", dcm1->img, dcm2->img);
	// for(int i=0; i < MAX_NUMBER_OF_DIMENSIONS; i++)
	//	printf("%d %d\n", dcm1->dimensionIndexValues[i], dcm2->dimensionIndexValues[i]);
	if (retval != 0)
		return retval; // sorted images
	// Check the dimensionIndexValues (useful for enhanced DICOM 4D series).
	// ->img is basically behaving as a (seriesNum, imageNum) sort key
	// concatenated into a (large) integer for qsort. That is unwieldy when
	// dimensionIndexValues need to be compared, because the existence of
	// uint128_t, uint256_t, etc. is not guaranteed. This sorts by
	// (seriesNum, ImageNum, div[0], div[1], ...), or if you think of it as a
	// number, the dimensionIndexValues come after the decimal point.
	for (int i = 0; i < MAX_NUMBER_OF_DIMENSIONS; ++i) {
		if (dcm1->dimensionIndexValues[i] < dcm2->dimensionIndexValues[i])
			return -1;
		else if (dcm1->dimensionIndexValues[i] > dcm2->dimensionIndexValues[i])
			return 1;
	}
	return retval;
} // compareTDCMsort()

int isSameFloatDouble(double a, double b) {
	// Kludge for bug in 0002,0016="DIGITAL_JACKET", 0008,0070="GE MEDICAL SYSTEMS" DICOM data: Orient field (0020:0037) can vary 0.00604261 == 0.00604273 !!!
	//  return (a == b); //naive approach does not have any tolerance for rounding errors
	return (fabs(a - b) <= 0.0001);
}

struct TWarnings { // generate a warning only once per set
	bool manufacturerVaries, modalityVaries, derivedVaries, acqNumVaries, dimensionVaries, dateTimeVaries, studyUidVaries, echoVaries, triggerVaries, phaseVaries, coilVaries, forceStackSeries, seriesUidVaries, nameVaries, nameEmpty, orientVaries, skipDerived;
};

TWarnings setWarnings() {
	TWarnings r;
	r.manufacturerVaries = false;
	r.modalityVaries = false;
	r.derivedVaries = false;
	r.acqNumVaries = false;
	r.dimensionVaries = false;
	r.dateTimeVaries = false;
	r.studyUidVaries = false;
	r.phaseVaries = false;
	r.echoVaries = false;
	r.triggerVaries = false;
	r.coilVaries = false;
	r.seriesUidVaries = false;
	r.forceStackSeries = false;
	r.nameVaries = false;
	r.nameEmpty = false;
	r.orientVaries = false;
	r.skipDerived = false;
	return r;
}

bool isSameSet(struct TDICOMdata d1, struct TDICOMdata d2, struct TDCMopts *opts, struct TWarnings *warnings, bool *isMultiEcho, bool *isNonParallelSlices, bool *isCoilVaries) {
	// returns true if d1 and d2 should be stacked together as a single output
	if (!d1.isValid)
		return false;
	if (!d2.isValid)
		return false;
	if ((opts->isVerbose < 2) && opts->isIgnoreDerivedAnd2D && (d1.isLocalizer || d2.isLocalizer || d1.isDerived || d2.isDerived) && (!warnings->skipDerived)) {
		printMessage("Skipping derived image(s). Run with `-v 2` for details\n");
		warnings->skipDerived = true;
	}
	if ((opts->isVerbose) && (d1.seriesNum == d2.seriesNum)) {
		// one would never want to combine in these situations: only raise warning for verbose modes to help troubleshooting
		if ((d1.manufacturer != d2.manufacturer) && (!warnings->manufacturerVaries)) {
			printMessage("Volumes not stacked: manufacturer varies.\n");
			warnings->manufacturerVaries = true;
		}
		if ((d1.modality != d2.modality) && (!warnings->modalityVaries)) {
			printMessage("Volumes not stacked: modality varies.\n");
			warnings->modalityVaries = true;
		}
		if ((d1.isDerived != d2.isDerived) && (!warnings->derivedVaries)) {
			printMessage("Volumes not stacked: derived varies.\n");
			warnings->derivedVaries = true;
		}
	}
	if (d1.manufacturer != d2.manufacturer)
		return false; // do not stack data from different vendors
	if (d1.modality != d2.modality)
		return false; // do not stack MR and CT data!
	if (d1.isDerived != d2.isDerived)
		return false; // do not stack raw and derived image types
	if (d1.isNoRF != d2.isNoRF)
		return false; // do not stack RF-off (noise) volumes with imaging volumes
	if ((d1.modality == kMODALITY_RTDOSE) && (strcmp(d1.instanceUID, d2.instanceUID) != 0))
		return false; // each RT Dose object is a complete grid with its own geometry and units
	if (((d1.modality == kMODALITY_SEG) || (d2.modality == kMODALITY_SEG)) && (strcmp(d1.instanceUID, d2.instanceUID) != 0))
		return false; // each SEG object is converted whole (saveDcm2NiiSEG reads one instance)
	if ((d1.isRadiograph || d2.isRadiograph) && (strcmp(d1.instanceUID, d2.instanceUID) != 0))
		return false; // radiographs (e.g. mammography CC and MLO views) are separate views, not slices
	if (d1.isUncalibratedTomo != d2.isUncalibratedTomo)
		return false; // calibration is read from the first file only
	bool isForceStackSeries = false;
	if ((opts->isForceStackDCE) && (d1.isStackableSeries) && (d2.isStackableSeries) && (d1.seriesNum != d2.seriesNum)) {
		if (!warnings->forceStackSeries)
			printMessage("Volumes stacked despite varying series number (use '-m o' to turn off merging).\n");
		warnings->forceStackSeries = true;
		isForceStackSeries = true;
	}
	if ((d1.manufacturer == kMANUFACTURER_SIEMENS) && (strcmp(d1.protocolName, d2.protocolName) == 0) && (strlen(d1.softwareVersions) > 4) && (strlen(d1.sequenceName) > 4) && (strlen(d2.sequenceName) > 4)) {
		if (strstr(d1.sequenceName, "_ep_b") && strstr(d2.sequenceName, "_ep_b") && (strstr(d1.softwareVersions, "VB13") || strstr(d1.softwareVersions, "VB12"))) {
			// Siemens B12/B13 users with a "DWI" but not "DTI" license would often create multi-series acquisitions
			if (!warnings->forceStackSeries)
				printMessage("Diffusion images stacked despite varying series number (early Siemens DTI).\n");
			warnings->forceStackSeries = true;
			isForceStackSeries = true;
		}
	}
	if (isForceStackSeries)
		;
	else if ((d1.isXA10A) && (d2.isXA10A) && (d1.seriesNum > 1000) && (d2.seriesNum > 1000)) {
		// kludge XA10A (0020,0011) increments [16001, 16002, ...] https://github.com/rordenlab/dcm2niix/issues/236
		// images from series 16001,16002 report different study times (0008,0030)!
		if ((d1.seriesNum / 1000) != (d2.seriesNum / 1000))
			return false;
	} else if (d1.seriesNum != d2.seriesNum)
		return false;
#ifdef mySegmentByAcq
	if (d1.acquNum != d2.acquNum)
		return false;
#endif
	bool isSameStudyInstanceUID = false;
	if ((strlen(d1.studyInstanceUID) > 1) && (strlen(d2.studyInstanceUID) > 1)) {
		if (strcmp(d1.studyInstanceUID, d2.studyInstanceUID) == 0)
			isSameStudyInstanceUID = true;
	}
	bool isSameTime = isSameFloatDouble(d1.dateTime, d2.dateTime);
	if ((isSameStudyInstanceUID) && (d1.isXA10A) && (d2.isXA10A))
		isSameTime = true; // kludge XA10A 0008,0030 incorrect https://github.com/rordenlab/dcm2niix/issues/236
	bool isDimensionVaries = ((d1.xyzDim[1] != d2.xyzDim[1]) || (d1.xyzDim[2] != d2.xyzDim[2]) || (d1.xyzDim[3] != d2.xyzDim[3]));
	if ((!isSameStudyInstanceUID) && (!isSameTime)) {
		if (opts->isForceStackDCE) {
			if (!warnings->studyUidVaries)
				printMessage("Slices stacked despite Study Date/Time (0008,0020;0008,0030) and Study UID (0020,000E) variation %12.12f ~= %12.12f\n", d1.dateTime, d2.dateTime);
			warnings->studyUidVaries = true;
		} else {
			if (!warnings->studyUidVaries)
				printMessage("Slices not stacked: Study Date/Time (0008,0020;0008,0030) and Study UID (0020,000E) varies %12.12f ~= %12.12f\n", d1.dateTime, d2.dateTime);
			warnings->studyUidVaries = true;
			return false;
		}
	}
	if (isDimensionVaries) {
		if (!warnings->dimensionVaries)
			printMessage("Slices not stacked: dimensions vary across slices\n");
		warnings->dimensionVaries = true;
		return false;
	}
#ifndef myIgnoreStudyTime
	// '-m y' stacks despite Study Time jitter when both UIDs match (e.g. TCIA/CTP anonymization)
	bool isForceSameUIDs = (opts->isForceStackSameSeries == 1) && isSameStudyInstanceUID && (d1.seriesUidCrc == d2.seriesUidCrc);
	if ((!isSameTime) && (!isForceSameUIDs)) { // beware, some vendors incorrectly store Image Time (0008,0033) as Study Time (0008,0030).
		if (!warnings->dateTimeVaries)
			printMessage("Slices not stacked: Study Date/Time (0008,0020;0008,0030) varies %12.12f ~= %12.12f (use '-m y' to merge if Study and Series UIDs match)\n", d1.dateTime, d2.dateTime);
		warnings->dateTimeVaries = true;
		return false;
	}
#endif
	bool isSameOrient = isSameFloatGE(d1.orient[1], d2.orient[1]) && isSameFloatGE(d1.orient[2], d2.orient[2]) && isSameFloatGE(d1.orient[3], d2.orient[3]) &&
						isSameFloatGE(d1.orient[4], d2.orient[4]) && isSameFloatGE(d1.orient[5], d2.orient[5]) && isSameFloatGE(d1.orient[6], d2.orient[6]);
	// Automatic CT stacking (-m 2) needs one orientation: orthogonal localizers in one series are separate images, not a tilted volume (gantry tilt keeps 0020,0037 fixed)
	if ((opts->isForceStackSameSeries == 2) && (d1.isXRay) && (!isSameOrient)) {
		if ((!warnings->orientVaries) && (!d1.isLocalizer))
			printMessage("Slices not stacked: orientation varies\n");
		warnings->orientVaries = true;
		*isNonParallelSlices = true;
		return false;
	}
	// Dixon water/fat/in/out-phase all report MAGNITUDE; checked before the force-stack (-m y) return,
	// else classic (one file per slice) Philips Dixon recon series merge all types into one file
	if ((!d1.isXRay) && (d1.dixonType != d2.dixonType)) {
		if (!warnings->phaseVaries)
			printMessage("Slices not stacked: Dixon water/fat/in-phase/out-of-phase types differ. Instances %d %d\n", d1.imageNum, d2.imageNum);
		warnings->phaseVaries = true;
		return false;
	}
	if ((opts->isForceStackSameSeries == 1) || ((opts->isForceStackSameSeries == 2) && (d1.isXRay))) {
		// "isForceStackSameSeries == 2" will automatically stack CT scans but not MR
		// if (((!(isSameFloat(d1.TE, d2.TE))) || (d1.echoNum != d2.echoNum)) && (!d1.isXRay)) {
		//	*isMultiEcho = true;
		//}
#ifdef USING_DCM2NIIXFSWRAPPER
		/* for mgh conversion set opts->isForceStackSameSeries = 1 by default, *isMultiEcho, *isNonParallelSlices, and *isCoilVaries remain unchanged.
		 *
		 * local variable isForceStackSeries is set to true if following condition met:
		 *  if ((opts->isForceStackDCE) && (d1.isStackableSeries) && (d2.isStackableSeries) && (d1.seriesNum != d2.seriesNum)) {
		 *    if (!warnings->forceStackSeries)
		 *      printMessage("Volumes stacked despite varying series number (use '-m o' to turn off merging).\n");
		 *    warnings->forceStackSeries = true;
		 *    isForceStackSeries = true;
		 *  }
		 */

		// printf("isForceStackSameSeries = true, seriesNum %ld, %ld, seriesInstanceUidCrc %d, %d\n", d1.seriesNum, d2.seriesNum, d1.seriesUidCrc, d2.seriesUidCrc);
#endif
		return true; // we will stack these images, even if they differ in the following attributes
	}
	if ((d1.isHasImaginary != d2.isHasImaginary) || (d1.isHasPhase != d2.isHasPhase) || (d1.isHasReal != d2.isHasReal)) {
		if (!warnings->phaseVaries)
			printMessage("Slices not stacked: some are phase/real/imaginary/phase maps, others are not. Instances %d %d\n", d1.imageNum, d2.imageNum);
		warnings->phaseVaries = true;
		return false;
	}
	if (!(isSameFloat(d1.TR, d2.TR))) {
		if (d1.numberOfTR > 1)
			return false;
		if (!warnings->echoVaries)
			printMessage("Slices not stacked: TR varies (%g, %g, issue 641). Use 'merge 2D slices' option to force stacking\n", d1.TR, d2.TR);
		*isMultiEcho = true;
		warnings->echoVaries = true;
		return false;
	}
	if (!(isSameFloat(d1.flipAngle, d2.flipAngle))) {
		if (!warnings->echoVaries)
			printMessage("Slices not stacked: flip angle varies (%g, %g, issue 646).\n", d1.TR, d2.TR);
		*isMultiEcho = true;
		warnings->echoVaries = true;
		return false;
	}
	// if ((d1.TE != d2.TE) || (d1.echoNum != d2.echoNum)) {
	if ((!(isSameFloat(d1.TE, d2.TE))) || (d1.echoNum != d2.echoNum)) {
		if ((!warnings->echoVaries) && (d1.isXRay)) // for CT/XRay we check DICOM tag 0018,1152 (XRayExposure)
			printMessage("Slices not stacked: X-Ray Exposure varies (exposure %g, %g; number %d, %d). Use 'merge 2D slices' option to force stacking\n", d1.TE, d2.TE, d1.echoNum, d2.echoNum);
		if ((!warnings->echoVaries) && (!d1.isXRay)) // for MRI
			printMessage("Slices not stacked: echo varies (TE %g, %g; echo %d, %d). Use 'merge 2D slices' option to force stacking\n", d1.TE, d2.TE, d1.echoNum, d2.echoNum);
		warnings->echoVaries = true;
		*isMultiEcho = true;
		return false;
	}
	if ((d1.triggerDelayTime != d2.triggerDelayTime) && (d1.manufacturer == kMANUFACTURER_PHILIPS) && (d1.aslFlags == kASL_FLAG_NONE)) { // issue 384
		if (!warnings->triggerVaries)
			printMessage("Slices not stacked: trigger time varies\n");
		warnings->triggerVaries = true;
		return false;
	}
	if (d1.coilCrc != d2.coilCrc) {
		if (opts->isForceStackDCE) {
			if (!warnings->coilVaries)
				printMessage("Slices stacked despite coil variation '%s' vs '%s' (use '-m o' to turn off merging)\n", d1.coilName, d2.coilName);
			warnings->coilVaries = true;
			*isCoilVaries = true;
		} else {
			if (!warnings->coilVaries)
				printMessage("Slices not stacked: coil varies '%s' vs '%s'\n", d1.coilName, d2.coilName);
			warnings->coilVaries = true;
			*isCoilVaries = true;
			return false;
		}
	}
	if ((strlen(d1.protocolName) < 1) && (strlen(d2.protocolName) < 1)) {
		if ((!warnings->nameEmpty) && (!d1.isMicroscopy))
			printWarning("Empty protocol name(s) (0018,1030)\n");
		warnings->nameEmpty = true;
	} else if ((strcmp(d1.protocolName, d2.protocolName) != 0)) {
		if (!warnings->nameVaries)
			printMessage("Slices not stacked: protocol name varies '%s' != '%s'\n", d1.protocolName, d2.protocolName);
		warnings->nameVaries = true;
		return false;
	}
	if ((*isNonParallelSlices) && (d1.CSA.mosaicSlices > 1))
		return false; // issue481
	if (!isSameOrient) {
		if ((!warnings->orientVaries) && (!d1.isNonParallelSlices) && (!d1.isLocalizer))
			printMessage("Slices not stacked: orientation varies (vNav or localizer?) [%g %g %g %g %g %g] != [%g %g %g %g %g %g]\n",
						 d1.orient[1], d1.orient[2], d1.orient[3], d1.orient[4], d1.orient[5], d1.orient[6],
						 d2.orient[1], d2.orient[2], d2.orient[3], d2.orient[4], d2.orient[5], d2.orient[6]);
		warnings->orientVaries = true;
		*isNonParallelSlices = true;
		return false;
	}
	if (d1.acquNum != d2.acquNum) {
		if ((!warnings->acqNumVaries) && (opts->isVerbose)) // virtually always people want to stack these
			printMessage("Slices stacked despite varying acquisition numbers (if this is not desired recompile with 'mySegmentByAcq')\n");
		warnings->acqNumVaries = true;
	}
	if ((!isForceStackSeries) && (d1.seriesUidCrc != d2.seriesUidCrc)) {
		if (!warnings->seriesUidVaries)
			printMessage("Slices not stacked: series instance UID varies (duplicates all other properties)\n");
		warnings->seriesUidVaries = true;
		return false;
	}
	return true;
} // isSameSet()

void freeNameList(struct TSearchList nameList) {
	if (nameList.numItems > 0) {
		unsigned long n = nameList.numItems;
		if (n > nameList.maxItems)
			n = nameList.maxItems; // assigned if (nameList->numItems < nameList->maxItems)
		for (unsigned long i = 0; i < n; i++)
			free(nameList.str[i]);
	}
	free(nameList.str);
}

#ifndef myDisableZLib
// Deflated Explicit VR Little Endian (1.2.840.10008.1.2.1.99) compresses the whole data set after the file meta
// group, so pixel offsets refer to the inflated stream. Write an inflated copy whose meta group names Explicit VR
// Little Endian; the caller reads that copy in place of fname and removes it when done.
static bool inflateDICOM(const char *fname, char *tmpName, size_t tmpLen) {
	FILE *fp = fopen(fname, "rb");
	if (!fp)
		return false;
	fseek(fp, 0, SEEK_END);
	long fileLen = ftell(fp);
	fseek(fp, 0, SEEK_SET);
	unsigned char *buf = (fileLen > 144) ? (unsigned char *)malloc(fileLen) : NULL;
	bool ok = buf && (fread(buf, 1, fileLen, fp) == (size_t)fileLen) && (memcmp(buf + 128, "DICM", 4) == 0);
	fclose(fp);
	size_t len = (size_t)fileLen, pos = 132, tsPos = 0, tsLen = 0, metaEnd = len;
	// (0002,0000) group length bounds the meta group: the deflate stream itself may begin with bytes 02 00
	if (ok && (len >= 144) && (memcmp(buf + 132, "\x02\x00\x00\x00UL\x04\x00", 8) == 0))
		metaEnd = 144 + ((size_t)buf[140] | ((size_t)buf[141] << 8) | ((size_t)buf[142] << 16) | ((size_t)buf[143] << 24));
	while (ok && (pos < metaEnd) && (pos + 8 <= len) && (buf[pos] == 0x02) && (buf[pos + 1] == 0x00)) { // meta group is always explicit VR little endian
		char vr[3] = {(char)buf[pos + 4], (char)buf[pos + 5], 0};
		bool isLongVR = strstr("OB OD OF OL OV OW SQ SV UC UN UR UT UV", vr) != NULL;
		size_t hdr = isLongVR ? 12 : 8;
		if (pos + hdr > len)
			ok = false;
		else {
			size_t vlen = isLongVR ? ((size_t)buf[pos + 8] | ((size_t)buf[pos + 9] << 8) | ((size_t)buf[pos + 10] << 16) | ((size_t)buf[pos + 11] << 24)) : ((size_t)buf[pos + 6] | ((size_t)buf[pos + 7] << 8));
			if (vlen > len - pos - hdr) {
				ok = false;
				break;
			}
			if ((buf[pos + 2] == 0x10) && (buf[pos + 3] == 0x00)) { // (0002,0010) TransferSyntaxUID
				tsPos = pos + hdr;
				tsLen = vlen;
			}
			pos += hdr + vlen;
		}
	}
	const char kExplicitLE[] = "1.2.840.10008.1.2.1";
	ok = ok && (pos < len) && ((metaEnd == len) || (pos == metaEnd)) && (tsLen >= strlen(kExplicitLE)) && (tsPos + tsLen <= pos);
	FILE *out = NULL;
	if (ok) {
		const char *dir = getenv("TMPDIR");
		if (!dir)
			dir = getenv("TEMP");
		if (!dir)
			dir = getenv("TMP");
		if (!dir)
			dir = "/tmp";
		static int nTemp = 0;
		for (int attempt = 0; (attempt < 100) && !out; attempt++) { // exclusive create: never follow a planted file or link
			snprintf(tmpName, tmpLen, "%s%cdcm2niix_inflate_%ld_%d.dcm", dir, kPathSeparator, (long)getpid(), nTemp++);
#ifdef _MSC_VER
			out = fopen(tmpName, "wbx"); // TEMP is per-user on Windows
#else
			int fd = open(tmpName, O_WRONLY | O_CREAT | O_EXCL, 0600); // owner-only: the copy holds the full source data set
			out = (fd < 0) ? NULL : fdopen(fd, "wb");
			if ((fd >= 0) && !out)
				close(fd);
#endif
		}
		memset(buf + tsPos, 0, tsLen); // same length as the deflate UID: pad with NUL
		memcpy(buf + tsPos, kExplicitLE, strlen(kExplicitLE));
		ok = out && (fwrite(buf, 1, pos, out) == pos);
	}
	if (ok) {
		z_stream s;
		memset(&s, 0, sizeof(z_stream));
		ok = inflateInit2(&s, -15) == Z_OK; // raw deflate, no zlib header
		s.next_in = buf + pos;
		s.avail_in = (unsigned int)(len - pos);
		unsigned char chunk[65536];
		size_t total = pos;
		int ret = Z_OK;
		while (ok && (ret != Z_STREAM_END)) {
			s.next_out = chunk;
			s.avail_out = sizeof(chunk);
			ret = inflate(&s, Z_NO_FLUSH);
			size_t n = sizeof(chunk) - s.avail_out;
			total += n;
			ok = ((ret == Z_OK) || (ret == Z_STREAM_END)) && (total < INT_MAX) && (fwrite(chunk, 1, n, out) == n); // offsets are int
			if (ok && (ret == Z_OK) && (n == 0) && (s.avail_in == 0))
				ok = false; // truncated stream
		}
		inflateEnd(&s);
	}
	if (out && (fclose(out) != 0))
		ok = false;
	if (!ok && out)
		remove(tmpName);
	free(buf);
	if (!ok)
		printError("Unable to inflate deflated transfer syntax: %s\n", fname);
	return ok;
}
#endif

// A deflated file is replaced by an inflated temporary copy (name swapped, header re-read). Returns true if a copy was made.
static bool readDeflatedDICOM(struct TSearchList *nameList, int i, struct TDICOMdata *d, struct TDCMprefs *prefs, struct TDTI4D *dti4D) {
#ifdef myDisableZLib
	return false;
#else
	char tmpName[2048];
	if ((!d->isDeflated) || (!inflateDICOM(nameList->str[i], tmpName, sizeof(tmpName))))
		return false;
	free(nameList->str[i]);
	nameList->str[i] = (char *)malloc(strlen(tmpName) + 1);
	strcpy(nameList->str[i], tmpName);
	char baseName[kDICOMStr];
	strcpy(baseName, d->imageBaseName); // '-f %b' names outputs after the original file, not the copy
	free_TDICOMdata_deID_CS(d);
	*d = readDICOMx(nameList->str[i], prefs, dti4D);
	strcpy(d->imageBaseName, baseName);
	return true;
#endif
}

static void removeInflated(struct TSearchList *nameList, bool *isInflated, size_t n) {
	if (!isInflated)
		return;
	for (size_t i = 0; i < n; i++)
		if (isInflated[i])
			remove(nameList->str[i]);
	free(isInflated);
}

// Encapsulated Uncompressed (.1.98) and Deflated Image Frame (.8.1): after the Basic Offset Table item each frame fills
// exactly one item (PS3.5 A.4.11, A.4.13). Writes the frames to out as one native pixel stream.
bool nii_readEncapsulatedNative(const char *fname, const struct TDICOMdata *d, uint64_t frameBits, int nFrames, unsigned char *out) {
	// bit counts are 64-bit: 512 MB wraps a 32-bit size_t (WASM)
	size_t frameBytes = (size_t)((frameBits + 7) >> 3);
	size_t paddedBytes = frameBytes + (frameBytes & 1);
	FILE *fp = ((frameBytes > 0) && (paddedBytes < INT_MAX)) ? fopen(fname, "rb") : NULL;
	unsigned char *frame = fp ? (unsigned char *)malloc(paddedBytes) : NULL;
	bool ok = frame && out && (fseek(fp, d->imageStart, SEEK_SET) == 0);
	if (ok && (frameBits & 7))
		memset(out, 0, (size_t)((nFrames * frameBits + 7) >> 3));
	unsigned char item[8] = {0};
	const unsigned char kItem[4] = {0xFE, 0xFF, 0x00, 0xE0};
	for (int f = -1; ok && (f < nFrames); f++) { // -1: offset table
		ok = (fread(item, 1, 8, fp) == 8) && (memcmp(item, kItem, 4) == 0);
		uint32_t len = (uint32_t)item[4] | ((uint32_t)item[5] << 8) | ((uint32_t)item[6] << 16) | ((uint32_t)item[7] << 24);
		if (!ok)
			break;
		if (f < 0) {
			ok = (len <= INT_MAX) && (fseek(fp, (long)len, SEEK_CUR) == 0);
			continue;
		}
		size_t n = len;
#ifndef myDisableZLib
		if (strcmp(d->transferSyntax, "1.2.840.10008.1.2.8.1") == 0) {
			unsigned char *cmp = (len > 0) ? (unsigned char *)malloc(len) : NULL;
			z_stream s;
			memset(&s, 0, sizeof(z_stream));
			ok = cmp && (fread(cmp, 1, len, fp) == len) && (inflateInit2(&s, -15) == Z_OK); // raw deflate, no zlib header
			if (ok) {
				s.next_in = cmp;
				s.avail_in = len;
				s.next_out = frame;
				s.avail_out = (unsigned int)paddedBytes;
				ok = inflate(&s, Z_FINISH) == Z_STREAM_END;
				n = s.total_out;
				inflateEnd(&s);
			}
			free(cmp);
		} else
#endif
			ok = (len <= paddedBytes) && (fread(frame, 1, len, fp) == len);
		ok = ok && ((n == frameBytes) || (n == paddedBytes));
		if (!ok)
			break;
		if ((frameBits & 7) == 0)
			memcpy(out + (size_t)f * frameBytes, frame, frameBytes);
		else // each item starts on a byte boundary, native frames do not
			for (uint64_t i = 0, b = f * frameBits; i < frameBits; i++, b++)
				out[b >> 3] |= ((frame[i >> 3] >> (i & 7)) & 1) << (b & 7);
	}
	if (fp)
		fclose(fp);
	free(frame);
	if (!ok)
		printError("Unable to read %d encapsulated frame(s) of %zu bytes: %s\n", nFrames, frameBytes, fname);
	return ok;
}

int singleDICOM(struct TDCMopts *opts, char *fname) {
	if (isDICOMfile(fname) == 0) {
		printError("Not a DICOM image : %s\n", fname);
		return 0;
	}
	struct TDICOMdata *dcmList = (struct TDICOMdata *)malloc(sizeof(struct TDICOMdata));
	struct TDTI4D *dti4D = (struct TDTI4D *)malloc(sizeof(struct TDTI4D));
	struct TSearchList nameList;
	struct TDCMprefs prefs;
	opts2Prefs(opts, &prefs);
	nameList.maxItems = 1;													  // larger requires more memory, smaller more passes
	nameList.str = (char **)malloc((nameList.maxItems + 1) * sizeof(char *)); // reserve one pointer (32 or 64 bits) per potential file
	nameList.numItems = 0;
	nameList.str[nameList.numItems] = (char *)malloc(strlen(fname) + 1);
	strcpy(nameList.str[nameList.numItems], fname);
	nameList.numItems++;
	TDCMsort *dcmSort = (TDCMsort *)malloc(sizeof(TDCMsort));
	dcmList[0].converted2NII = 1;
	dcmList[0] = readDICOMx(nameList.str[0], &prefs, dti4D); // ignore compile warning - memory only freed on first of 2 passes
	bool isInflated = readDeflatedDICOM(&nameList, 0, &dcmList[0], &prefs, dti4D);
	int ret = EXIT_FAILURE;
	if (dcmList[0].isDeflated) // inflate failed: never save the undecoded data set
		goto singleExit;
	if (dcmList[0].imageStart == 1) { // parser abort marker (unsupported transfer syntax, waveform): never save undecoded data
		if (dcmList[0].compressionScheme == kCompressJP2K)
			printWarning("Unsupported JPEG2000 transfer syntax (use dcm2niix compiled with OpenJPEG)\n");
		ret = kEXIT_NO_VALID_FILES_FOUND;
		goto singleExit;
	}
	// dcmList[0] = readDICOMv(nameList.str[0], opts->isVerbose, opts->compressFlag, dti4D); //ignore compile warning - memory only freed on first of 2 passes
	if (opts->isIgnoreSeriesInstanceUID)
		dcmList[0].seriesUidCrc = dcmList[0].seriesNum;
	fillTDCMsort(dcmSort[0], 0, dcmList[0]);
	ret = saveDcm2Nii(1, dcmSort, dcmList, &nameList, *opts, dti4D);
singleExit:
	if (isInflated)
		remove(nameList.str[0]);
	freeNameList(nameList);
	free(dti4D);
	free(dcmSort);
	free_TDICOMdata_deID_CS(&dcmList[0]);
	free(dcmList);
	return ret;
} // singleDICOM()

size_t fileBytes(const char *fname) {
	FILE *fp = fopen(fname, "rb");
	if (!fp)
		return 0;
	fseek(fp, 0, SEEK_END);
	size_t fileLen = ftell(fp);
	fclose(fp);
	return fileLen;
} // fileBytes()

int searchDirForDICOM(char *path, struct TSearchList *nameList, int maxDepth, int depth, struct TDCMopts *opts) {
	int ret = kEXIT_NOMINAL;
	tinydir_dir dir;
	tinydir_open(&dir, path);
	while (dir.has_next) {
		tinydir_file file;
		file.is_dir = 0; // avoids compiler warning: this is set by tinydir_readfile
		tinydir_readfile(&dir, &file);
		// printMessage("%s\n", file.name);
		char filename[768] = "";
		strcat(filename, path);
		strcat(filename, kFileSep);
		strcat(filename, file.name);
		if ((file.is_dir) && (depth < maxDepth) && (file.name[0] != '.')) {
			int tmp = searchDirForDICOM(filename, nameList, maxDepth, depth + 1, opts);
			if (tmp != kEXIT_NOMINAL)
				ret = tmp;		 // e.g. found ecat
		} else if (!file.is_reg) // ignore files "." and ".."
			;
		else if ((strlen(file.name) < 1) || (file.name[0] == '.'))
			; // printMessage("skipping hidden file %s\n", file.name);
		else if ((strlen(file.name) == 8) && (strcicmp(file.name, "DICOMDIR") == 0))
			; // printMessage("skipping DICOMDIR\n");
		else if ((isDICOMfile(filename) > 0) || (isExt(filename, ".par"))) {
			if (nameList->numItems < nameList->maxItems) {
				nameList->str[nameList->numItems] = (char *)malloc(strlen(filename) + 1);
				strcpy(nameList->str[nameList->numItems], filename);
			}
			nameList->numItems++;
			// printMessage("dcm %lu %s \n",nameList->numItems, filename);
#ifndef USING_R
		} else {
			if (fileBytes(filename) > 2048) {
				int tmp = convert_foreign(filename, *opts);
				if (tmp == EXIT_SUCCESS)
					ret = tmp; // e.g. found ecat
			}
#ifdef MY_DEBUG
			printMessage("Not a dicom:\t%s\n", filename);
#endif
#endif
		}
		tinydir_next(&dir);
	}
	tinydir_close(&dir);
	return ret;
} // searchDirForDICOM()

int removeGSPDuplicates(int nConvert, struct TDCMsort dcmSort[], struct TDICOMdata dcmList[]) {
	// Siemens can add a copy of one slice as a graphic slice positioning (GSP) image (PR 1074).
	// Keep it if it may be the sole copy of its slice or match another volume, see docs/PARSER_GOTCHAS.md
	int iGSP = -1, nGSP = 0;
	for (int i = 0; i < nConvert; i++)
		if (bidsFindTokenBdy(dcmList[dcmSort[i].indx].imageType, "GSP")) {
			iGSP = i;
			nGSP++;
		}
	if ((nGSP != 1) || (nConvert < 3))
		return nConvert;
	bool isDuplicate = false;
	// ponytail: O(n^2), but only with a lone GSP image: <1 ms for 1000 images
	for (int i = 1; i < nConvert; i++)
		for (int j = 0; j < i; j++) {
			const float *a = dcmList[dcmSort[i].indx].patientPosition, *b = dcmList[dcmSort[j].indx].patientPosition;
			if ((fabs(a[1] - b[1]) < 0.01) && (fabs(a[2] - b[2]) < 0.01) && (fabs(a[3] - b[3]) < 0.01)) { // false if NaN
				if ((i != iGSP) && (j != iGSP))
					return nConvert; // multiple volumes
				isDuplicate = true;
			}
		}
	if (!isDuplicate)
		return nConvert;
	nConvert--;
	for (int i = iGSP; i < nConvert; i++)
		dcmSort[i] = dcmSort[i + 1];
	printMessage("Graphic slice position (GSP) image duplicates an acquired slice. Removed.\n");
	return nConvert;
} // removeGSPDuplicates()

int removeDuplicates(int nConvert, struct TDCMsort dcmSort[]) {
	// done AFTER sorting, so duplicates will be sequential
	if (nConvert < 2)
		return nConvert;
	int nDuplicates = 0;
	for (int i = 1; i < nConvert; i++) {
		if (compareTDCMsort(&dcmSort[i], &dcmSort[i - 1]) == 0) {
			nDuplicates++;
		} else {
			dcmSort[i - nDuplicates].img = dcmSort[i].img;
			dcmSort[i - nDuplicates].indx = dcmSort[i].indx;
			for (int j = 0; j < MAX_NUMBER_OF_DIMENSIONS; ++j)
				dcmSort[i - nDuplicates].dimensionIndexValues[j] = dcmSort[i].dimensionIndexValues[j];
		}
	}
	if (nDuplicates > 0)
		printMessage("%d images have identical time, series, acquisition and instance values. DUPLICATES REMOVED.\n", nDuplicates);
	return nConvert - nDuplicates;
} // removeDuplicates()

int removeDuplicatesVerbose(int nConvert, struct TDCMsort dcmSort[], struct TSearchList *nameList) {
	// done AFTER sorting, so duplicates will be sequential
	if (nConvert < 2)
		return nConvert;
	int nDuplicates = 0;
	for (int i = 1; i < nConvert; i++) {
		if (compareTDCMsort(&dcmSort[i], &dcmSort[i - 1]) == 0) {
			printMessage("\t%s\t=\t%s\n", nameList->str[dcmSort[i - 1].indx], nameList->str[dcmSort[i].indx]);
			nDuplicates++;
		} else {
			dcmSort[i - nDuplicates].img = dcmSort[i].img;
			dcmSort[i - nDuplicates].indx = dcmSort[i].indx;
			for (int j = 0; j < MAX_NUMBER_OF_DIMENSIONS; ++j)
				dcmSort[i - nDuplicates].dimensionIndexValues[j] = dcmSort[i].dimensionIndexValues[j];
		}
	}
	if (nDuplicates > 0)
		printMessage("%d images have identical time, series, acquisition and instance values. Duplicates removed.\n", nDuplicates);
	return nConvert - nDuplicates;
} // removeDuplicatesVerbose()

int convert_parRec(char *fnm, struct TDCMopts opts) {
	// sample dataset from Ed Gronenschild <ed.gronenschild@maastrichtuniversity.nl>
	struct TSearchList nameList;
	int ret = EXIT_FAILURE;
	nameList.numItems = 1;
	nameList.maxItems = 1;
	nameList.str = (char **)malloc((nameList.maxItems + 1) * sizeof(char *)); // we reserve one pointer (32 or 64 bits) per potential file
	struct TDICOMdata *dcmList = (struct TDICOMdata *)malloc(nameList.numItems * sizeof(struct TDICOMdata));
	nameList.str[0] = (char *)malloc(strlen(fnm) + 1);
	strcpy(nameList.str[0], fnm);
	// nameList.str[0] = (char *)malloc(strlen(opts.indir)+1);
	// strcpy(nameList.str[0],opts.indir);
	struct TDTI4D *dti4D = (struct TDTI4D *)malloc(sizeof(struct TDTI4D));
	dcmList[0] = nii_readParRec(nameList.str[0], opts.isVerbose, dti4D, false);
	struct TDCMsort dcmSort[1];
	dcmSort[0].indx = 0;
	if (dcmList[0].isValid)
		ret = saveDcm2Nii(1, dcmSort, dcmList, &nameList, opts, dti4D);
	free(dti4D);
	for (int i = 0; i < (int)nameList.numItems; i++)
		free_TDICOMdata_deID_CS(&dcmList[i]);
	free(dcmList); // if (nConvertTotal == 0)
	if (nameList.numItems < 1)
		printMessage("No valid PAR/REC files were found\n");
	freeNameList(nameList);
	return ret;
} // convert_parRec()

#define BUFFSIZE 32768

static bool isSameFileContent(const char *a, const char *b) {
	// Byte-compare two files (size first, then content). In rename mode this
	// distinguishes a true duplicate (identical -> the same DICOM appears twice,
	// harmless) from a naming collision (distinct files share one output name ->
	// the -f template is not unique enough).
	FILE *fa = fopen(a, "rb");
	FILE *fb = fopen(b, "rb");
	bool same = false;
	if ((fa != NULL) && (fb != NULL)) {
		fseek(fa, 0, SEEK_END);
		fseek(fb, 0, SEEK_END);
		if (ftell(fa) == ftell(fb)) { // identical size: compare bytes
			rewind(fa);
			rewind(fb);
			same = true;
			unsigned char ba[BUFFSIZE], bb[BUFFSIZE];
			size_t na;
			while ((na = fread(ba, 1, BUFFSIZE, fa)) > 0) {
				if ((fread(bb, 1, BUFFSIZE, fb) != na) || (memcmp(ba, bb, na) != 0)) {
					same = false;
					break;
				}
			}
			if (ferror(fa) || ferror(fb)) // a read error ends the loop just like EOF: never call that identical
				same = false;
		}
	}
	if (fa != NULL)
		fclose(fa);
	if (fb != NULL)
		fclose(fb);
	return same;
}

int copyFile(char *src_path, char *dst_path, struct TDCMopts *opts) {
	unsigned char buffer[BUFFSIZE];
	FILE *fin = fopen(src_path, "rb");
	if (fin == NULL) {
		// the R wrapper records a source->target mapping for every EXIT_SUCCESS
		printError("Check file permissions: Unable to open input %s\n", src_path);
		return EXIT_FAILURE;
	}
	if (is_fileexists(dst_path)) {
		fclose(fin); // was leaked on every conflict
		if (isSameFileContent(src_path, dst_path))
			opts->numRenameSkip++; // byte-identical duplicate: summarized once at end (nii_loadDir)
		else {
			printWarning("Naming conflict: distinct input '%s' maps to existing '%s' — use a more specific -f template\n", src_path, dst_path);
			opts->numRenameConflict++;
		}
		return EXIT_SUCCESS;
	}
	FILE *fou = fopen(dst_path, "wb");
	if (fou == NULL) {
		fclose(fin);
		printError("Check file permission. Unable to open output %s\n", dst_path);
		return EXIT_FAILURE;
	}
	size_t bytes;
	bool isCopyOk = true;
	while (isCopyOk && ((bytes = fread(buffer, 1, BUFFSIZE, fin)) != 0))
		isCopyOk = (fwrite(buffer, 1, bytes, fou) == bytes);
	if (ferror(fin))
		isCopyOk = false;
	fclose(fin);
	if (fclose(fou) != 0) // a full disk surfaces here, not at fwrite: the stream buffers
		isCopyOk = false;
	if (!isCopyOk) { // a truncated DICOM left on disk reads as a naming conflict on the next run
		remove(dst_path);
		printError("Unable to write output %s\n", dst_path);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}

#ifdef USING_R

// This implementation differs enough from the mainline one to be separated
int searchDirRenameDICOM(char *path, int maxDepth, int depth, struct TDCMopts *opts) {
	// The tinydir_open_sorted function reads the whole directory at once,
	// which is necessary in this context since we may be creating new
	// files in the same directory, which we don't want to further examine
	tinydir_dir dir;
	int count = 0;
	if (tinydir_open_sorted(&dir, path) != 0)
		return -1;
	for (size_t i = 0; i < dir.n_files; i++) {
		// If this directory entry is a subdirectory, search it recursively
		tinydir_file &file = dir._files[i];
		const std::string sourcePath = std::string(path) + kFileSep + file.name;
		char *sourcePathPtr = const_cast<char *>(sourcePath.c_str());
		if ((file.is_dir) && (depth < maxDepth) && (file.name[0] != '.')) {
			const int subdirectoryCount = searchDirRenameDICOM(sourcePathPtr, maxDepth, depth + 1, opts);
			if (subdirectoryCount < 0) {
				tinydir_close(&dir);
				return -1;
			}
			count += subdirectoryCount;
		} else if (file.is_reg && strlen(file.name) > 0 && file.name[0] != '.' && strcicmp(file.name, "DICOMDIR") != 0 && isDICOMfile(sourcePathPtr)) {
			TDICOMdata dcm = readDICOM(sourcePathPtr);
			if (dcm.imageNum > 0) {
				if ((opts->isIgnoreDerivedAnd2D) && ((dcm.isLocalizer) || (strcmp(dcm.sequenceName, "_tfl2d1") == 0) || (strcmp(dcm.sequenceName, "_fl3d1_ns") == 0) || (strcmp(dcm.sequenceName, "_fl2d1") == 0))) {
					printMessage("Ignoring localizer %s\n", sourcePathPtr);
					opts->ignoredPaths.push_back(sourcePath);
				} else if ((opts->isIgnoreDerivedAnd2D && dcm.isDerived)) {
					printMessage("Ignoring derived %s\n", sourcePathPtr);
					opts->ignoredPaths.push_back(sourcePath);
				} else {
					// Create an initial file name
					char outname[PATH_MAX] = {""};
					if (dcm.echoNum > 1)
						dcm.isMultiEcho = true;
					nii_createFilename(dcm, outname, *opts);
					// If the file name part of the target path has no extension, add ".dcm"
					std::string targetPath(outname);
					std::string targetStem, targetExtension;
					const size_t periodLoc = targetPath.find_last_of('.');
					if (periodLoc == targetPath.length() - 1) {
						targetStem = targetPath.substr(0, targetPath.length() - 1);
						targetExtension = ".dcm";
					} else if (periodLoc == std::string::npos || periodLoc < targetPath.find_last_of("\\/")) {
						targetStem = targetPath;
						targetExtension = ".dcm";
					} else {
						targetStem = targetPath.substr(0, periodLoc);
						targetExtension = targetPath.substr(periodLoc);
					}
					// Deduplicate the target path to avoid overwriting existing files
					targetPath = targetStem + targetExtension;
					GetRNGstate();
					while (is_fileexists(targetPath.c_str())) {
						std::ostringstream suffix;
						unsigned suffixValue = static_cast<unsigned>(round(R::unif_rand() * (R_pow_di(2.0, 24) - 1.0)));
						suffix << std::hex << std::setfill('0') << std::setw(6) << suffixValue;
						targetPath = targetStem + "_" + suffix.str() + targetExtension;
					}
					PutRNGstate();
					// Copy the file, unless the source and target paths are the same
					if (targetPath.compare(sourcePath) == 0) {
						if (opts->isVerbose > 1)
							printMessage("Skipping %s, which would be copied onto itself\n", sourcePathPtr);
					} else if (copyFile(sourcePathPtr, const_cast<char *>(targetPath.c_str()), opts) == EXIT_SUCCESS) {
						opts->sourcePaths.push_back(sourcePath);
						opts->targetPaths.push_back(targetPath);
						count++;
						if (opts->isVerbose > 0)
							printMessage("Copying %s -> %s\n", sourcePathPtr, targetPath.c_str());
					} else {
						printWarning("Unable to copy to path %s\n", targetPath.c_str());
					}
				}
				free_TDICOMdata_deID_CS(&dcm); // dcm goes out of scope; release its heap deID_CS[]
			}
		}
	}
	tinydir_close(&dir);
	return count;
}

#else

int searchDirRenameDICOM(char *path, int maxDepth, int depth, struct TDCMopts *opts) {
	int retAll = 0;
	tinydir_dir dir;
	if (tinydir_open_sorted(&dir, path) != 0) {
		if (opts->isVerbose > 0)
			printMessage("Unable to open %s\n", path);
		return -1;
	}
	if (dir.n_files < 1) {
		if (opts->isVerbose > 0)
			printMessage("No files in %s\n", path);
		return 0;
	}
	if (opts->isVerbose > 0)
		printMessage("Found %zu items in %s\n", dir.n_files, path); //%lu -> %zu
	for (size_t i = 0; i < dir.n_files; i++) {
		// If this directory entry is a subdirectory, search it recursively
		tinydir_file &file = dir._files[i];
		char filename[768] = "";
		strcat(filename, path);
		strcat(filename, kFileSep);
		strcat(filename, file.name);
		if ((file.is_dir) && (depth < maxDepth) && (file.name[0] != '.')) {
			int retSub = searchDirRenameDICOM(filename, maxDepth, depth + 1, opts);
			if (retSub < 0)
				return retSub;
			retAll += retSub;
		} else if (!file.is_reg) // ignore files "." and ".."
			;
		else if ((strlen(file.name) < 1) || (file.name[0] == '.'))
			; // printMessage("skipping hidden file %s\n", file.name);
		else if ((strlen(file.name) == 8) && (strcicmp(file.name, "DICOMDIR") == 0))
			; // printMessage("skipping DICOMDIR\n");
		else if (isDICOMfile(filename) > 0) {
			// printMessage("dcm %s \n", filename);
			struct TDICOMdata dcm = readDICOM(filename); // ignore compile warning - memory only freed on first of 2 passes
#ifndef myDisableZLib
			char tmpName[2048];
			if (dcm.isDeflated && inflateDICOM(filename, tmpName, sizeof(tmpName))) { // header from an inflated copy; the original is copied
				char baseName[kDICOMStr];
				strcpy(baseName, dcm.imageBaseName);
				free_TDICOMdata_deID_CS(&dcm);
				dcm = readDICOM(tmpName);
				strcpy(dcm.imageBaseName, baseName);
				remove(tmpName);
			} else if (dcm.isDeflated)
				opts->numRenameConflict++; // inflate failed: not renamed, report partial failure
#endif
			//~ if ((dcm.isValid) &&((dcm.totalSlicesIn4DOrder != NULL) ||(dcm.patientPositionNumPhilips > 1) || (dcm.CSA.numDti > 1))) { //4D dataset: dti4D arrays require huge amounts of RAM - write this immediately
			if (dcm.imageNum > 0) { // use imageNum instead of isValid to convert non-images (kWaveformSq will have instance number but is not a valid image)
				if ((opts->isIgnoreDerivedAnd2D) && ((dcm.isLocalizer) || (strcmp(dcm.sequenceName, "_tfl2d1") == 0) || (strcmp(dcm.sequenceName, "_fl3d1_ns") == 0) || (strcmp(dcm.sequenceName, "_fl2d1") == 0))) {
					printMessage("Ignoring localizer %s\n", filename);
				} else if ((opts->isIgnoreDerivedAnd2D && dcm.isDerived)) {
					printMessage("Ignoring derived %s\n", filename);
				} else {
					char outname[PATH_MAX] = {""};
					if (dcm.echoNum > 1)
						dcm.isMultiEcho = true; // last resort: Siemens gives different echoes the same image number: avoid overwriting, e.g "-f %r.dcm" should generate "1.dcm", "1_e2.dcm" for multi-echo volumes
					nii_createFilename(dcm, outname, *opts);
					// if (isDcmExt) strcat (outname,".dcm");
					int ret = copyFile(filename, outname, opts);
					if (ret != EXIT_SUCCESS) {
						printError("Unable to rename all DICOM images.\n");
						return -1;
					}
					retAll += 1;
					if (opts->isVerbose > 0)
						printMessage("Renaming %s -> %s\n", filename, outname);
				}
			}
			free_TDICOMdata_deID_CS(&dcm); // dcm goes out of scope; release its heap deID_CS[]
		}
		tinydir_next(&dir);
	}
	tinydir_close(&dir);
	return retAll;
} // searchDirForDICOM()

#endif // USING_R

// Timing
#define myTimer

//"BubbleSort" method uses nested "for i = 0..nDCM; for j = i+1..nDCM"
// the alternative is to quick-sort based on seriesUID and only test for matches in buckets where seriesUID matches
// the advantage of the bubble sort method is that it has been used extensively
// the quick sort method should be faster when handling thousands of files.
// difference very small for typical datasets (~0.1s for 3200 DICOMs)
// #define myBubbleSort
#ifndef myBubbleSort
struct TCRCsort {
	uint64_t indx;
	uint32_t crc;
};

void fillTCRCsort(struct TCRCsort &tcrcref, const uint64_t indx, const uint32_t crc) {
	tcrcref.indx = indx;
	tcrcref.crc = crc;
}

int compareTCRCsort(void const *item1, void const *item2) {
	// for quicksort http://blog.ablepear.com/2011/11/objective-c-tuesdays-sorting-arrays.html
	struct TCRCsort const *dcm1 = (const struct TCRCsort *)item1;
	struct TCRCsort const *dcm2 = (const struct TCRCsort *)item2;
	if (dcm1->crc < dcm2->crc)
		return -1;
	else if (dcm1->crc > dcm2->crc)
		return 1;
	return 0; // tie
}
#endif

#ifdef myTimer
int reportProgress(int progressPct, float frac) {
	int newProgressPct = round(100.0 * frac);
	const int kMinPct = 5;								   // e.g. if 10 then report 0.1, 0.2, 0.3...
	newProgressPct = (newProgressPct / kMinPct) * kMinPct; // if MinPct is 5 and we are 87 percent done report 85%
	if (newProgressPct == progressPct)
		return progressPct;
	if (newProgressPct != progressPct) // only report for change
		printProgress((float)newProgressPct / 100.0);
	return newProgressPct;
}
#endif

int nii_loadDirCore(char *indir, struct TDCMopts *opts) {
#ifdef USING_DCM2NIIXFSWRAPPER
	memset(&mrifsStruct, 0, sizeof(mrifsStruct));
#endif

	struct TSearchList nameList;
	int nConvertTotal = 0;
#if defined(_WIN64) || defined(_WIN32) || defined(USING_R)
	nameList.maxItems = 24000; // larger requires more memory, smaller more passes
#else						   // UNIX, not R
	nameList.maxItems = 96000; // larger requires more memory, smaller more passes
#endif
	// progress variables
	const float kStage1Frac = 0.05; // e.g. finding files requires ~05pct
	const float kStage2Frac = 0.45; // e.g. reading headers and converting 4D files requires ~45pct
	const float kStage3Frac = 0.50; // e.g. converting 2D/3D files to 3D/4D files requires ~50pct
	int progressPct = 0;			// proportion correct, 0..100
	if (opts->isProgress)
		progressPct = reportProgress(-1, 0.0); // report 0%
#ifdef myTimer
	clock_t start = clock();
#endif
	if ((is_fileNotDir(opts->indir)) && isExt(opts->indir, ".txt")) {
		nameList.str = (char **)malloc((nameList.maxItems + 1) * sizeof(char *)); // reserve one pointer (32 or 64 bits) per potential file
		nameList.numItems = 0;
		FILE *fp = fopen(opts->indir, "r"); // textDICOM
		if (fp == NULL)
			return EXIT_FAILURE;
		char dcmname[2048];
		while (fgets(dcmname, sizeof(dcmname), fp)) {
			int sz = (int)strlen(dcmname);
			if (sz > 0 && dcmname[sz - 1] == '\n')
				dcmname[sz - 1] = 0; // Unix LF
			if (sz > 1 && dcmname[sz - 2] == '\r')
				dcmname[sz - 2] = 0;									  // Windows CR/LF
			if ((!is_fileexists(dcmname)) || (!is_fileNotDir(dcmname))) { //<-this will accept meta data
				fclose(fp);
				printError("Problem with file '%s'\n", dcmname);
				return EXIT_FAILURE;
			}
			if (nameList.numItems < nameList.maxItems) {
				nameList.str[nameList.numItems] = (char *)malloc(strlen(dcmname) + 1);
				strcpy(nameList.str[nameList.numItems], dcmname);
			}
			nameList.numItems++;
		}
		fclose(fp);
		if (nameList.numItems >= nameList.maxItems) {
			printError("Too many file names in '%s'\n", opts->indir);
			return EXIT_FAILURE;
		}
		if (nameList.numItems < 1)
			return kEXIT_NO_VALID_FILES_FOUND;
		printMessage("Found %lu files in '%s'\n", nameList.numItems, opts->indir);
	} else {
		// 1: find filenames of dicom files: up to two passes if we found more files than we allocated memory
		for (int i = 0; i < 2; i++) {
			nameList.str = (char **)malloc((nameList.maxItems + 1) * sizeof(char *)); // reserve one pointer (32 or 64 bits) per potential file
			nameList.numItems = 0;
			int ret = searchDirForDICOM(indir, &nameList, opts->dirSearchDepth, 0, opts);
			if (ret == EXIT_SUCCESS) // e.g. converted ECAT
				nConvertTotal++;
			if (nameList.numItems <= nameList.maxItems)
				break;
			freeNameList(nameList);
			nameList.maxItems = nameList.numItems + 1;
			// printMessage("Second pass required, found %ld images\n", nameList.numItems);
		}
		if (nameList.numItems < 1) {
			if ((opts->dirSearchDepth > 0) && (nConvertTotal < 1))
				printError("Unable to find any DICOM images in %s (or subfolders %d deep)\n", indir, opts->dirSearchDepth);
			else // keep silent for dirSearchDepth = 0 - presumably searching multiple folders
			{
			};
			free(nameList.str); // ignore compile warning - memory only freed on first of 2 passes
			if (nConvertTotal > 0)
				return EXIT_SUCCESS; // e.g. converted ECAT
			return kEXIT_NO_VALID_FILES_FOUND;
		}
	}
	size_t nDcm = nameList.numItems;
	printMessage("Found %lu DICOM file(s)\n", nameList.numItems); // includes images and other non-image DICOMs
	if (opts->onlySearchDirForDICOM == 2) {
		printMessage("List of DICOM file(s):\n");
		for (int i = 0; i < nameList.numItems; i++)
			printMessage("%s\n", nameList.str[i]);
		printMessage("End of list (%lu in total)\n", nameList.numItems);
	}
#ifdef myTimer
	if (opts->isProgress > 1)
		printMessage("Stage 1 (Count number of DICOMs) required %f seconds.\n", ((float)(clock() - start)) / CLOCKS_PER_SEC);
	start = clock();
#endif
	if (opts->isProgress)
		progressPct = reportProgress(progressPct, kStage1Frac); // proportion correct, 0..100															// struct TDICOMdata dcmList [nameList.numItems]; //<- this exhausts the stack for large arrays
	struct TDICOMdata *dcmList = (struct TDICOMdata *)malloc(nameList.numItems * sizeof(struct TDICOMdata));
	struct TDTI4D *dti4D = (struct TDTI4D *)malloc(sizeof(struct TDTI4D));
	struct TDCMprefs prefs;
	opts2Prefs(opts, &prefs);
	bool compressionWarning = false;
	bool convertError = false;
	bool isAnyJP2K = false;
	bool isDcmExt = isExt(opts->filename, ".dcm"); // "%r.dcm" with multi-echo should generate "1.dcm", "1e2.dcm"
	bool *isInflated = NULL;					   // temporary inflated copies of deflated files, removed before returning
	if (isDcmExt)
		opts->filename[strlen(opts->filename) - 4] = 0; // "%s_%r.dcm" -> "%s_%r"
														// consider OpenMP
														// g++-9 -I. main_console.cpp nii_foreign.cpp nii_dicom.cpp jpg_0XC3.cpp ujpeg.cpp nifti1_io_core.cpp nii_ortho.cpp nii_dicom_batch.cpp -o dcm2niix -DmyDisableOpenJPEG -fopenmp
	for (int i = 0; i < (int)nDcm; i++) {
		if ((isExt(nameList.str[i], ".par")) && (isDICOMfile(nameList.str[i]) < 1)) {
			// strcpy(opts->indir, nameList.str[i]); //set to original file name, not path
			dcmList[i] = clear_dicom_data();
			dcmList[i].converted2NII = 1;
			int ret = convert_parRec(nameList.str[i], *opts);
			if (ret == EXIT_SUCCESS)
				nConvertTotal++;
			else
				convertError = true;
			continue;
		}
		dcmList[i] = readDICOMx(nameList.str[i], &prefs, dti4D); // ignore compile warning - memory only freed on first of 2 passes
		if ((!opts->isRenameNotConvert) && readDeflatedDICOM(&nameList, i, &dcmList[i], &prefs, dti4D)) { // rename mode copies the original
			if (!isInflated)
				isInflated = (bool *)calloc(nDcm, sizeof(bool));
			if (isInflated)
				isInflated[i] = true;
			else
				remove(nameList.str[i]); // cannot track it: drop the copy now
		} else if (dcmList[i].isDeflated && !opts->isRenameNotConvert)
			convertError = true; // inflate failed: report partial conversion
		if (dcmList[i].compressionScheme == kCompressJP2K)
			isAnyJP2K = true;
		// dcmList[i] = readDICOMv(nameList.str[i], opts->isVerbose, opts->compressFlag, dti4D); //ignore compile warning - memory only freed on first of 2 passes
		if (opts->isIgnoreSeriesInstanceUID)
			dcmList[i].seriesUidCrc = dcmList[i].seriesNum;
		// if (!dcmList[i].isValid) printf(">>>>Not a valid DICOM %s\n", nameList.str[i]);
		if ((dcmList[i].isValid) && ((dcmList[i].xyzDim[4] > 1) || (dti4D->sliceOrder[0] >= 0) || (dcmList[i].CSA.numDti > 1))) { // 4D dataset: dti4D arrays require huge amounts of RAM - write this immediately
			struct TDCMsort dcmSort[1];
			fillTDCMsort(dcmSort[0], i, dcmList[i]);
			dcmList[i].converted2NII = 1;
			int ret = saveDcm2Nii(1, dcmSort, dcmList, &nameList, *opts, dti4D);
			if (ret == EXIT_SUCCESS)
				nConvertTotal++;
			else
				convertError = true;
		}
		if ((dcmList[i].compressionScheme != kCompressNone) && (!compressionWarning) && (opts->compressFlag != kCompressNone) && ((opts->isVerbose > 1))) {
			compressionWarning = true; // generate once per conversion rather than once per image
			printMessage("Image Decompression is new: please validate conversions\n");
		}
		if (opts->isProgress)
			progressPct = reportProgress(progressPct, kStage1Frac + (kStage2Frac * (float)i / (float)nDcm)); // proportion correct, 0..100
	}
	if ((kCompressSupport != kCompressJP2K) && isAnyJP2K) {
		printWarning("Unsupported JPEG2000 transfer syntax (use dcm2niix compiled with OpenJPEG)\n");
	}
#ifdef myTimer
	if (opts->isProgress > 1)
		printMessage("Stage 2 (Read DICOM headers, Convert 4D) required %f seconds.\n", ((float)(clock() - start)) / CLOCKS_PER_SEC);
	start = clock();
#endif
	if ((opts->isRenameNotConvert) || (opts->onlySearchDirForDICOM != 0)) {
		for (int i = 0; i < (int)nameList.numItems; i++)
			free_TDICOMdata_deID_CS(&dcmList[i]);
		removeInflated(&nameList, isInflated, nDcm);
		free(dcmList);
		free(dti4D);
		return EXIT_SUCCESS;
	}
#ifdef USING_R
	if (opts->isScanOnly) {
		TWarnings warnings = setWarnings();
		// Create the first series from the first DICOM file
		TDicomSeries firstSeries;
		struct TDCMopts listOpts = *opts; // scan only: names must not create folders or delete files
		listOpts.numSeries = -1;
		listOpts.isRenameNotConvert = false;
		char firstSeriesName[2048] = "";
		nii_createFilename(dcmList[0], firstSeriesName, listOpts);
		firstSeries.name = firstSeriesName;
		firstSeries.representativeData = dcmList[0];
		// dcmList[0] owns deID_CS[]; null the shallow copy in the retained R-side struct.
		firstSeries.representativeData.deID_CS = NULL;
		firstSeries.representativeData.deID_CS_n = 0;
		firstSeries.representativeData.isMrsRef = false; // audit H2 follow-up; see ~line 10567
		firstSeries.files.push_back(nameList.str[0]);
		opts->series.push_back(firstSeries);
		// Iterate over the remaining files
		for (size_t i = 1; i < nDcm; i++) {
			bool matched = false;
			// If the file matches an existing series, add it to the corresponding file list
			for (size_t j = 0; j < opts->series.size(); j++) {
				bool isMultiEcho = false, isNonParallelSlices = false, isCoilVaries = false;
				if (isSameSet(opts->series[j].representativeData, dcmList[i], opts, &warnings, &isMultiEcho, &isNonParallelSlices, &isCoilVaries)) {
					opts->series[j].files.push_back(nameList.str[i]);
					matched = true;
					break;
				}
			}
			// If not, create a new series object
			if (!matched) {
				TDicomSeries nextSeries;
				char nextSeriesName[2048] = "";
				nii_createFilename(dcmList[i], nextSeriesName, listOpts);
				nextSeries.name = nextSeriesName;
				nextSeries.representativeData = dcmList[i];
				// dcmList[i] owns deID_CS[]; null the shallow copy in the retained R-side struct.
				nextSeries.representativeData.deID_CS = NULL;
				nextSeries.representativeData.deID_CS_n = 0;
				nextSeries.representativeData.isMrsRef = false; // audit H2 follow-up; see ~line 10567
				nextSeries.files.push_back(nameList.str[i]);
				opts->series.push_back(nextSeries);
			}
		}
		// To avoid a spurious warning below
		nConvertTotal = nDcm;
	} else {
#endif
#ifdef myBubbleSort
		// 3: stack DICOMs with the same Series
		struct TWarnings warnings = setWarnings();
		for (int i = 0; i < (int)nDcm; i++) {
			if ((dcmList[i].converted2NII == 0) && (dcmList[i].isValid)) {
				int nConvert = 0;
				bool isMultiEcho = false;
				bool isNonParallelSlices = false;
				bool isCoilVaries = false;
				for (int j = i; j < (int)nDcm; j++)
					if (isSameSet(dcmList[i], dcmList[j], opts, &warnings, &isMultiEcho, &isNonParallelSlices, &isCoilVaries))
						nConvert++;
				if (nConvert < 1)
					nConvert = 1; // prevents compiler warning for next line: never executed since j=i always causes nConvert ++
				TDCMsort *dcmSort = (TDCMsort *)malloc(nConvert * sizeof(TDCMsort));
				nConvert = 0;
				for (int j = i; j < (int)nDcm; j++) {
					isMultiEcho = false;
					isCoilVaries = false;
					isNonParallelSlices = false;
					if (isSameSet(dcmList[i], dcmList[j], opts, &warnings, &isMultiEcho, &isNonParallelSlices, &isCoilVaries)) {
						dcmList[j].converted2NII = 1; // do not reprocess repeats
						fillTDCMsort(dcmSort[nConvert], j, dcmList[j]);
						nConvert++;
					} else {
						if (isNonParallelSlices) {
							dcmList[i].isNonParallelSlices = true;
							dcmList[j].isNonParallelSlices = true;
						}
						if (isMultiEcho) {
							dcmList[i].isMultiEcho = true;
							dcmList[j].isMultiEcho = true;
						}
						if (isCoilVaries) {
							dcmList[i].isCoilVaries = true;
							dcmList[j].isCoilVaries = true;
						}
					} // unable to stack images: mark files that may need file name dis-ambiguation
				}
				qsort(dcmSort, nConvert, sizeof(struct TDCMsort), compareTDCMsort); // sort based on series and image numbers....
				// dcmList[dcmSort[0].indx].isMultiEcho = isMultiEcho;
				if (opts->isVerbose)
					nConvert = removeDuplicatesVerbose(nConvert, dcmSort, &nameList);
				else
					// nConvert = removeDuplicatesVerbose(nConvert, dcmSort, &nameList);
					nConvert = removeDuplicates(nConvert, dcmSort);
				nConvert = removeGSPDuplicates(nConvert, dcmSort, dcmList);
				int ret = saveDcm2Nii(nConvert, dcmSort, dcmList, &nameList, *opts, dti4D);
				if (ret == EXIT_SUCCESS)
					nConvertTotal += nConvert;
				else
					convertError = true;
				free(dcmSort);
			} // convert all images of this series
		}
#else // avoid bubble sort - do not check all images for match, only those with identical series instance UID
	// 3: stack DICOMs with the same Series
	struct TWarnings warnings = setWarnings();
	// sort by series instance UID ... avoids bubble-sort penalty
	TCRCsort *crcSort = (TCRCsort *)malloc(nDcm * sizeof(TCRCsort));
	for (int i = 0; i < (int)nDcm; i++)
		fillTCRCsort(crcSort[i], i, dcmList[i].seriesUidCrc);
	qsort(crcSort, nDcm, sizeof(struct TCRCsort), compareTCRCsort); // sort based on series and image numbers....
	int *convertIdxs = (int *)malloc(sizeof(int) * (nDcm));
	for (int i = 0; i < (int)nDcm; i++) {
		int ii = crcSort[i].indx;
		if (dcmList[ii].converted2NII)
			continue;
		if (!dcmList[ii].isValid) {
			if ((dcmList[ii].modality == kMODALITY_RTDOSE) && (dcmList[ii].imageStart > 0) && ((opts->numSeries == 0) || ((opts->numSeries > 0) && isSeriesSelected(&dcmList[ii], -1, *opts))))
				convertError = true; // rejected dose grid: report partial conversion (DVH-only and unselected series excluded)
			continue;
		}

#ifdef USING_DCM2NIIXFSWRAPPER
		if (opts->numSeries > 0) {
			double seriesNum = (double)dcmList[ii].seriesUidCrc;
			if (!isSameDouble(opts->seriesNumber[0], seriesNum))
				continue; // we convert one series at a time, skip the ones that we are not interested in
		}
#endif

		int nConvert = 0;
		bool isMultiEcho = false;
		bool isNonParallelSlices = false;
		bool isCoilVaries = false;
		int jMax = i;
		for (int j = i; j < (int)nDcm; j++) {
			int ji = crcSort[j].indx;
			if (dcmList[ii].seriesUidCrc != dcmList[ji].seriesUidCrc)
				break; // seriesUID no longer matches no need to examine any subsequent images
			jMax = j;
			if (isSameSet(dcmList[ii], dcmList[ji], opts, &warnings, &isMultiEcho, &isNonParallelSlices, &isCoilVaries)) {
				dcmList[ji].converted2NII = 1; // do not reprocess repeats
				convertIdxs[nConvert] = ji;
				nConvert++;
			}
		} // for all images with same seriesUID as first one

		// MGH set Opts.isForceStackSameSeries = 1 by default, isMultiEcho, isNonParallelSlices, isCoilVaries remain false for MGH default run after isSameSet
		if ((isNonParallelSlices) && (dcmList[ii].CSA.mosaicSlices > 1) && (nConvert > 0)) { // issue481: if ANY volumes are non-parallel, save ALL as 3D
			printWarning("Saving mosaics with non-parallel slices as 3D (issue 481)\n");
			for (int j = i; j < (int)nDcm; j++) {
				int ji = crcSort[j].indx;
				if (dcmList[ii].seriesUidCrc != dcmList[ji].seriesUidCrc)
					break;
				dcmList[ji].converted2NII = 1;
				dcmList[ji].isNonParallelSlices = true;
				if (isMultiEcho)
					dcmList[ji].isMultiEcho = true;
				if (isCoilVaries)
					dcmList[ji].isCoilVaries = true;
				struct TDCMsort dcmSort[1];
				fillTDCMsort(dcmSort[0], ji, dcmList[ji]);
				int ret = saveDcm2Nii(1, dcmSort, dcmList, &nameList, *opts, dti4D);
				if (ret == EXIT_SUCCESS)
					nConvertTotal++;
				else
					convertError = true;
			}
			continue;
		} // issue481
		// issue 381: ensure all images are informed if there are variations in echo, parallel slices, coil name:
		if (isMultiEcho)
			for (int j = i; j <= jMax; j++) {
				int ji = crcSort[j].indx;
				dcmList[ji].isMultiEcho = true;
			}
		if (isNonParallelSlices)
			for (int j = i; j <= jMax; j++) {
				int ji = crcSort[j].indx;
				dcmList[ji].isNonParallelSlices = true;
			}
		if (isCoilVaries)
			for (int j = i; j <= jMax; j++) {
				int ji = crcSort[j].indx;
				dcmList[ji].isCoilVaries = true;
			}
		TDCMsort *dcmSort = (TDCMsort *)malloc(nConvert * sizeof(TDCMsort));
		for (int j = 0; j < nConvert; j++)
			fillTDCMsort(dcmSort[j], convertIdxs[j], dcmList[convertIdxs[j]]);
		qsort(dcmSort, nConvert, sizeof(struct TDCMsort), compareTDCMsort); // sort based on series and image numbers....
		if (opts->isVerbose)
			nConvert = removeDuplicatesVerbose(nConvert, dcmSort, &nameList);
		else
			nConvert = removeDuplicates(nConvert, dcmSort);
		nConvert = removeGSPDuplicates(nConvert, dcmSort, dcmList);
		int ret = saveDcm2Nii(nConvert, dcmSort, dcmList, &nameList, *opts, dti4D);
		if (ret == EXIT_SUCCESS)
			nConvertTotal += nConvert;
		else
			convertError = true;
		free(dcmSort);
		if (opts->isProgress)
			progressPct = reportProgress(progressPct, kStage1Frac + kStage2Frac + (kStage3Frac * (float)nConvertTotal / (float)nDcm)); // proportion correct, 0..100
	}
	free(convertIdxs);
	free(crcSort);
#endif
#ifdef USING_R
	}
#endif
#ifdef myTimer
	if (opts->isProgress > 1)
		printMessage("Stage 3 (Convert 2D and 3D images) required %f seconds.\n", ((float)(clock() - start)) / CLOCKS_PER_SEC);
#endif
	if (opts->isProgress)
		progressPct = reportProgress(progressPct, 1); // proportion correct, 0..100
	for (int i = 0; i < (int)nameList.numItems; i++)
		free_TDICOMdata_deID_CS(&dcmList[i]);
	free(dcmList);
	free(dti4D);
	removeInflated(&nameList, isInflated, nDcm);
	freeNameList(nameList);
	if (convertError) {
		if (nConvertTotal == 0)
			return EXIT_FAILURE; // nothing converted
		printError("Converted %d of %zu files\n", nConvertTotal, nDcm);
		// printError("Converted %d of %lu files\n", nConvertTotal, nDcm);
		return kEXIT_SOME_OK_SOME_BAD; // partial failure
	}
	if (nConvertTotal == 0) {
		printMessage("No valid DICOM images were found\n"); // we may have found valid DICOM files but they are not DICOM images
		return kEXIT_NO_VALID_FILES_FOUND;
	}
	return EXIT_SUCCESS;
} // nii_loadDirCore()

int nii_loadDirOneDirAtATime(char *path, struct TDCMopts *opts, int maxDepth, int depth) {
	// return kEXIT_NO_VALID_FILES_FOUND if no files in ANY sub folders
	// return EXIT_FAILURE if ANY failure
	// return EXIT_SUCCESS if no failures and at least one image converted
	int ret = nii_loadDirCore(path, opts);
	if (ret == EXIT_FAILURE)
		return ret;
	tinydir_dir dir;
	tinydir_open(&dir, path);
	while (dir.has_next) {
		tinydir_file file;
		file.is_dir = 0; // avoids compiler warning: this is set by tinydir_readfile
		tinydir_readfile(&dir, &file);
		char filename[768] = "";
		strcat(filename, path);
		strcat(filename, kFileSep);
		strcat(filename, file.name);
		if ((file.is_dir) && (depth < maxDepth) && (file.name[0] != '.')) {
			int retSub = nii_loadDirOneDirAtATime(filename, opts, maxDepth, depth + 1);
			if (retSub == EXIT_FAILURE)
				return retSub;
			if (retSub == EXIT_SUCCESS)
				ret = retSub;
		}
		tinydir_next(&dir);
	}
	tinydir_close(&dir);
	if (ret == kEXIT_NO_VALID_FILES_FOUND)
		printError("Unable to find any DICOM images in %s (or subfolders %d deep)\n", path, opts->dirSearchDepth);
	return ret;
}

int nii_loadDir(struct TDCMopts *opts) {
	// Identifies all the DICOM files in a folder and its subfolders
	if (strlen(opts->indir) < 1) {
		printMessage("No input\n");
		return EXIT_FAILURE;
	}
	char indir[512];
	strcpy(indir, opts->indir);
	bool isFile = is_fileNotDir(indir);
	if (isFile) // if user passes ~/dicom/mr1.dcm we will look at all files in ~/dicom
		dropFilenameFromPath(opts->indir);
	dropTrailingFileSep(opts->indir);
	if (!is_dir(opts->indir, true)) {
		printError("Input folder invalid: %s\n", opts->indir);
		return kEXIT_INPUT_FOLDER_INVALID;
	}
	// pigz advisory (issue #1027): pigz is probed in setDefaultOpts, before -v/verbose
	// are parsed, so it must be reported here — once per run, only when actually
	// gz-compressing without pigz (and, for zlib builds, only when verbose).
#ifdef myDisableZLib
	if ((opts->isGz) && (strlen(opts->pigzname) < 1))
		printMessage("Compression requires 'pigz' installed\n");
#else
	if ((opts->isGz) && (strlen(opts->pigzname) < 1) && (opts->isVerbose > 0))
		printMessage("Compression will be faster with 'pigz' installed\n");
#endif
#ifdef USING_R
	// Full file paths are only used by R/divest when reorganising DICOM files
	if (opts->isRenameNotConvert) {
#endif
		if (strlen(opts->outdir) < 1) {
			strcpy(opts->outdir, opts->indir);
		} else
			dropTrailingFileSep(opts->outdir);
		if (!is_dir(opts->outdir, true)) {
#ifdef myUseInDirIfOutDirUnavailable
			printWarning("Output folder invalid %s will try %s\n", opts->outdir, opts->indir);
			strcpy(opts->outdir, opts->indir);
#else
		printError("Output folder invalid: %s\n", opts->outdir);
		return kEXIT_OUTPUT_FOLDER_INVALID;
#endif
		}
		// check file permissions
		if ((opts->isCreateBIDS != false) || (opts->isOnlyBIDS != true)) { // output files expected: either BIDS or images
			int w = access(opts->outdir, W_OK);
			if (w != 0) {
#ifdef USE_CWD_IF_OUTDIR_NO_WRITE
				char outdir[512];
				strcpy(outdir, opts->outdir);
				strcpy(opts->outdir, opts->indir);
				w = access(opts->outdir, W_OK);
				if (w != 0) {
					printError("Unable to write to output folder: %s\n", outdir);
					return kEXIT_OUTPUT_FOLDER_READ_ONLY;
				} else
					printWarning("Writing to working directory, unable to write to output folder: %s\n", outdir);
#else
			printError("Unable to write to output folder: %s\n", opts->outdir);
			return kEXIT_OUTPUT_FOLDER_READ_ONLY;
#endif
			}
		}
#ifdef USING_R
	}
#endif
	getFileNameX(opts->indirParent, opts->indir, 512);
	if (opts->numSeries == kSeriesListJSON) { // start an empty array; each series appends
		char fn[2048];
		seriesListJSONPath(fn, sizeof(fn), opts->outdir);
		FILE *fp = fopen(fn, "wb");
		bool ok = (fp != NULL) && (fputs("[]\n", fp) >= 0);
		if (fp)
			ok = (fclose(fp) == 0) && ok;
		if (!ok) {
			remove(fn);
			printError("Unable to write series listing %s\n", fn);
			return kEXIT_OUTPUT_FOLDER_READ_ONLY;
		}
	}
#ifndef USING_R
	if (isFile && ((isExt(indir, ".v"))))
		return convert_foreign(indir, *opts);
#endif
	if (isFile && ((isExt(indir, ".par")) || (isExt(indir, ".rec")))) {
		char pname[512], rname[512];
		strcpy(pname, indir);
		strcpy(rname, indir);
		changeExt(pname, "PAR");
		changeExt(rname, "REC");
#ifndef _MSC_VER // Linux is case sensitive, #include <unistd.h>
		if (access(rname, F_OK) != 0)
			changeExt(rname, "rec");
		if (access(pname, F_OK) != 0)
			changeExt(pname, "par");
#endif
		if (is_fileNotDir(rname) && is_fileNotDir(pname)) {
			// strcpy(opts->indir, pname); //set to original file name, not path
			return convert_parRec(pname, *opts);
		};
	}
	if (isFile && (opts->isOnlySingleFile) && isExt(indir, ".txt")) {
		strcpy(opts->indir, indir);
		return nii_loadDirCore(opts->indir, opts);
	}
	if (opts->isRenameNotConvert) {
		opts->numRenameSkip = 0;
		opts->numRenameConflict = 0;
		int nConvert = searchDirRenameDICOM(opts->indir, opts->dirSearchDepth, 0, opts);
		if (nConvert < 0)
			return kEXIT_RENAME_ERROR;
#ifdef USING_R
		printMessage("Renamed %d DICOMs\n", nConvert);
#else
		printMessage("Converted %d DICOMs\n", nConvert);
#endif
		if (opts->numRenameSkip > 0)
			printMessage("%d duplicate(s) skipped (byte-identical to already-saved file)\n", opts->numRenameSkip);
		if (opts->numRenameConflict > 0) // distinct inputs collided on one output name
			return kEXIT_SOME_OK_SOME_BAD;
		return EXIT_SUCCESS;
	}
	if ((isFile) && (opts->isOnlySingleFile))
		return singleDICOM(opts, indir);
	if (opts->isOneDirAtATime) {
		int maxDepth = opts->dirSearchDepth;
		opts->dirSearchDepth = 0;
		strcpy(indir, opts->indir);
		return nii_loadDirOneDirAtATime(indir, opts, maxDepth, 0);
	} else
		return nii_loadDirCore(opts->indir, opts);
} // nii_loadDir()

#if defined(_WIN64) || defined(_WIN32) || defined(USING_R)
#else // UNIX, not R

int findpathof(char *pth, const char *exe) {
	// Find executable by searching the PATH environment variable.
	//  http://www.linuxquestions.org/questions/programming-9/get-full-path-of-a-command-in-c-117965/
	char *searchpath;
	char *beg, *end;
	int stop, found;
	size_t len;
	if (strchr(exe, '/') != NULL) {
		if (realpath(exe, pth) == NULL)
			return 0;
		return is_exe(pth);
	}
	searchpath = getenv("PATH");
	if (searchpath == NULL)
		return 0;
	if (strlen(searchpath) <= 0)
		return 0;
	beg = searchpath;
	stop = 0;
	found = 0;
	do {
		end = strchr(beg, ':');
		if (end == NULL) {
			len = strlen(beg);
			if (len == 0)
				return 0;
			// gcc 8.1 warning: specified bound depends on the length of the source argument
			// https://developers.redhat.com/blog/2018/05/24/detecting-string-truncation-with-gcc-8/
			// strncpy(pth, beg, len);
			strcpy(pth, beg);
			stop = 1;
		} else {
			strncpy(pth, beg, end - beg);
			pth[end - beg] = '\0';
			len = end - beg;
		}
		// gcc8.1 warning: specified bound depends on the length of the source argument
		// if (pth[len - 1] != '/') strncat(pth, "/", 1);
		if (pth[len - 1] != '/')
			strcat(pth, "/");
		strncat(pth, exe, PATH_MAX - len);
		found = is_exe(pth);
		if (!stop)
			beg = end + 1;
	} while (!stop && !found);
	if (!found)
		strcpy(pth, "");
	return found;
}
#endif

#ifndef USING_R
void readFindPigz(struct TDCMopts *opts, const char *argv[]) {
#if defined(_WIN64) || defined(_WIN32)
	strcpy(opts->pigzname, "pigz.exe");
	if (is_exe(opts->pigzname))
		return;
	if (!is_exe(opts->pigzname)) {
		char exepth[PATH_MAX];
		strcpy(exepth, argv[0]);
		dropFilenameFromPath(exepth); //, opts.pigzname);
		char appendChar[2] = {"a"};
		appendChar[0] = kPathSeparator;
		strcat(exepth, appendChar);
		strcat(exepth, opts->pigzname);
		strcpy(opts->pigzname, exepth);
	}
	if (is_exe(opts->pigzname))
		return;
	HMODULE hModule = GetModuleHandle(NULL);
	if (hModule != NULL) {
		// https://stackoverflow.com/questions/1528298/get-path-of-executable
		char exepth[PATH_MAX];
		GetModuleFileName(hModule, exepth, (sizeof(exepth)));
		dropFilenameFromPath(exepth); //, opts.pigzname);
		char appendChar[2] = {"a"};
		appendChar[0] = kPathSeparator;
		strcat(exepth, appendChar);
		strcpy(opts->pigzname, "pigz.exe");
		strcat(exepth, opts->pigzname);
		strcpy(opts->pigzname, exepth);
	}
	if (is_exe(opts->pigzname))
		return;
	strcpy(opts->pigzname, ""); // not found: detection only; advisory emitted at conversion (nii_loadDir)
	return;
#else // if windows else linux
	char str[PATH_MAX];
	// possible pigz names
	const char *names[] = {
		"pigz",
		"pigz_mricron",
		"pigz_afni",
	};
#define n_nam (sizeof(names) / sizeof(const char *))
	for (int n = 0; n < (int)n_nam; n++) {
		if (findpathof(str, names[n])) {
			strcpy(opts->pigzname, str);
			return;
		}
	}
	// possible pigz paths
	const char *pths[] = {
		"/usr/local/bin/",
		"/usr/bin/",
		"/opt/homebrew/bin/",
	};
#define n_pth (sizeof(pths) / sizeof(const char *))
	char exepth[PATH_MAX];
	strcpy(exepth, argv[0]);
	dropFilenameFromPath(exepth); //, opts.pigzname);
	char appendChar[2] = {"a"};
	appendChar[0] = kPathSeparator;
	if (exepth[strlen(exepth) - 1] != kPathSeparator)
		strcat(exepth, appendChar);
	// see if pigz in any path
	for (int n = 0; n < (int)n_nam; n++) {
		// printf ("%d: %s\n", n, names[n]);
		for (int p = 0; p < (int)n_pth; p++) {
			strcpy(str, pths[p]);
			strcat(str, names[n]);
			if (is_exe(str))
				goto pigzFound;
		} // p
		// check exepth
		strcpy(str, exepth);
		strcat(str, names[n]);
		if (is_exe(str))
			goto pigzFound;
	} // n
	// Failure: pigz not found (pigzname stays ""). Detection only — advisory
	// emitted at conversion time (nii_loadDir), where verbose/isGz are known.
	return;
pigzFound: // Success
	strcpy(opts->pigzname, str);
// printMessage("Found pigz: %s\n", str);
#endif
} // readFindPigz()
#endif

void setDefaultOpts(struct TDCMopts *opts, const char *argv[]) { // either "setDefaultOpts(opts,NULL)" or "setDefaultOpts(opts,argv)" where argv[0] is path to search
	strcpy(opts->pigzname, "");
#ifndef USING_R
	if (argv != NULL)
		readFindPigz(opts, argv);
#endif
#ifdef myEnableJasper
	opts->compressFlag = kCompressJP2K; // JASPER for JPEG2000
#else
#ifdef myDisableOpenJPEG
	opts->compressFlag = kCompressNone; // no decompressor
#else
	opts->compressFlag = kCompressJP2K; // OPENJPEG for JPEG2000
#endif
#endif
	// printMessage("%d %s\n",opts->compressFlag, opts->compressname);
	strcpy(opts->outdir, "");
	strcpy(opts->indir, "");
	// strcpy(opts->pigzname, ""); // do this BEFORE readFindPigz()
	strcpy(opts->optsname, "");
	strcpy(opts->indirParent, "");
	strcpy(opts->imageComments, "");
	strcpy(opts->bidsSubject, "");
	strcpy(opts->bidsSession, "");
	strcpy(opts->bidsRoot, "");
	opts->isBidsRoot = false;
	opts->isOnlySingleFile = false; // convert all files in a directory, not just a single file
	opts->isOneDirAtATime = false;
	opts->isRenameNotConvert = false;
	opts->isGuessBidsFilename = true;
	opts->isForceStackSameSeries = 2; // automatic: stack CTs, do not stack MRI
	opts->isForceStackDCE = true;
	opts->isIgnoreSeriesInstanceUID = false;
	opts->isIgnoreDerivedAnd2D = false;
	opts->isForceOnsetTimes = true;
	opts->isPhilipsFloatNotDisplayScaling = true;
	opts->isIgnoreIntensityScaling = false;
	opts->isCrop = false;
	opts->isRotate3DAcq = true;
	opts->isGz = false;
	opts->isZStd = false;
	opts->isSaveNativeEndian = true;
	opts->isAddNamePostFixes = true; // e.g. "_e2" added for second echo
	opts->isTestx0021x105E = false;	 // GE test slice times stored in 0021,105E
	opts->diffCyclingModeGE = -1;
	opts->isIgnoreTriggerTimes = false;
	opts->isKeepDirectionVaries = false;
	opts->saveFormat = kSaveFormatNIfTI;
	opts->isPipedGz = false; // e.g. pipe data directly to pigz instead of saving uncompressed to disk
	opts->isSave3D = false;
	opts->dirSearchDepth = 5;
	opts->onlySearchDirForDICOM = 0;
	opts->isProgress = 0;
	opts->nameConflictBehavior = kNAME_CONFLICT_ADD_SUFFIX;
	opts->numRenameSkip = 0;
	opts->numRenameConflict = 0;
#ifdef myDisableZLib
	opts->gzLevel = 6;
#else
	opts->gzLevel = MZ_DEFAULT_LEVEL; //-1;
#endif
	// opts->isMaximize16BitRange = kMaximize16BitRange_False; //e.g. if INT16 image has range 0..500 scale to be 0..50000 with hdr.scl_slope = hdr.scl_slope * 0.01
	opts->isMaximize16BitRange = kMaximize16BitRange_Raw; // future version will use this option as default: preserve UINT16 even if it can be losslessly converted to INT16
	opts->isFlipY = true;								  // false: images in raw DICOM orientation, true: image rows flipped to cartesian coordinates
	opts->isRGBplanar = false;							  // false for NIfTI (RGBRGB...), true for Analyze (RRR..RGGG..GBBB..B)
	opts->isCreateBIDS = true;
	opts->isOnlyBIDS = false;
	opts->isSortDTIbyBVal = false;
#ifdef myNoAnonymizeBIDS
	opts->isAnonymizeBIDS = false;
#else
	opts->isAnonymizeBIDS = true;
#endif
	opts->isOmitPiiBIDS = false; // `-ba o` opts in to PII-strip / keep-dates
	opts->isCreateText = false;
#ifdef myDebug
	opts->isVerbose = true;
#else
	opts->isVerbose = false;
#endif
	opts->isTiltCorrect = true;
	opts->isEquidistantCorrect = true;
	opts->numSeries = 0;
	memset(opts->seriesNumber, 0, sizeof(opts->seriesNumber));
	strcpy(opts->filename, "%f_%p_%t_%s");
	opts->isDumpNotConvert = false;
} // setDefaultOpts()

#if defined(_WIN64) || defined(_WIN32)
// windows has unusual file permissions for many users - lets save preferences to the registry
void saveIniFile(struct TDCMopts opts) {
	HKEY hKey;
	if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\dcm2nii", 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
		RegCloseKey(hKey);
		return;
	}
	printMessage("Saving defaults to registry\n");
	DWORD dwValue = opts.isGz;
	RegSetValueExA(hKey, "isGZ", 0, REG_DWORD, reinterpret_cast<BYTE *>(&dwValue), sizeof(dwValue));
	dwValue = opts.isMaximize16BitRange;
	RegSetValueExA(hKey, "isMaximize16BitRange", 0, REG_DWORD, reinterpret_cast<BYTE *>(&dwValue), sizeof(dwValue));
	RegSetValueExA(hKey, "filename", 0, REG_SZ, (LPBYTE)opts.filename, strlen(opts.filename) + 1);
	RegCloseKey(hKey);
} // saveIniFile()

void readIniFile(struct TDCMopts *opts, const char *argv[]) {
	setDefaultOpts(opts, argv);
	HKEY hKey;
	DWORD vSize = 0;
	DWORD dwDataType = 0;
	DWORD dwValue = 0;
	// RegOpenKeyEx(RegOpenKeyEx, key, 0, accessRights, keyHandle);
	// if(RegOpenKeyEx(HKEY_CURRENT_USER,(WCHAR)"Software\\dcm2nii", 0, KEY_QUERY_VALUE,&hKey) != ERROR_SUCCESS) {
	if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\dcm2nii", 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS) {
		RegCloseKey(hKey);
		return;
	}
	vSize = sizeof(dwValue);
	// if(RegQueryValueExA(hKey,"isGZ", 0, (LPDWORD )&dwDataType, (&dwValue), &vSize) == ERROR_SUCCESS)
	if (RegQueryValueExA(hKey, "isGZ", 0, (LPDWORD)&dwDataType, reinterpret_cast<BYTE *>(&dwValue), &vSize) == ERROR_SUCCESS)
		opts->isGz = dwValue;
	if (RegQueryValueExA(hKey, "isMaximize16BitRange", 0, (LPDWORD)&dwDataType, reinterpret_cast<BYTE *>(&dwValue), &vSize) == ERROR_SUCCESS)
		opts->isMaximize16BitRange = dwValue;
	vSize = 512;
	char buffer[512];
	if (RegQueryValueExA(hKey, "filename", 0, NULL, (LPBYTE)buffer, &vSize) == ERROR_SUCCESS)
		strcpy(opts->filename, buffer);
	RegCloseKey(hKey);
} // readIniFile()

#else
// for Unix we will save preferences in a hidden text file in the home directory
#define STATUSFILENAME "/.dcm2nii.ini"

void readIniFile(struct TDCMopts *opts, const char *argv[]) {
	setDefaultOpts(opts, argv);
	snprintf(opts->optsname, kOptsStr, "%s%s", getenv("HOME"), STATUSFILENAME);
	FILE *fp = fopen(opts->optsname, "r");
	if (fp == NULL)
		return;
	char Setting[255], Value[255];
	// while ( fscanf(fp, "%[^=]=%s\n", Setting, Value) == 2 ) {
	// while ( fscanf(fp, "%[^=]=%s\n", Setting, Value) == 2 ) {
	while (fscanf(fp, "%[^=]=%[^\n]\n", Setting, Value) == 2) {
		// printMessage(">%s<->'%s'\n",Setting,Value);
		if (strcmp(Setting, "isGZ") == 0)
			opts->isGz = atoi(Value);
		if (strcmp(Setting, "isMaximize16BitRange") == 0)
			opts->isMaximize16BitRange = atoi(Value);
		else if (strcmp(Setting, "isBIDS") == 0)
			opts->isCreateBIDS = atoi(Value);
		else if (strcmp(Setting, "filename") == 0)
			strcpy(opts->filename, Value);
	}
	fclose(fp);
} // readIniFile()

void saveIniFile(struct TDCMopts opts) {
	FILE *fp = fopen(opts.optsname, "w");
	// printMessage("%s\n",localfilename);
	if (fp == NULL)
		return;
	printMessage("Saving defaults file %s\n", opts.optsname);
	fprintf(fp, "isGZ=%d\n", opts.isGz);
	fprintf(fp, "isMaximize16BitRange=%d\n", opts.isMaximize16BitRange);
	fprintf(fp, "isBIDS=%d\n", opts.isCreateBIDS);
	fprintf(fp, "filename=%s\n", opts.filename);
	fclose(fp);
} // saveIniFile()

#endif

#ifdef USING_DCM2NIIXFSWRAPPER
// this function outputs information in imageList.dat for dcmunpack
// the following fields from struct TDICOMdata are printed:
//   patientName  seriesNum  studyDate  studyTime  TE  TR  flipAngle  xyzMM[1]\xyzMM[2]  phaseEncodingRC  pixelBandwidth  dicom-file  imageType
void dcmListDump(int nConvert, struct TDCMsort dcmSort[], struct TDICOMdata dcmList[], struct TSearchList *nameList, struct TDCMopts opts) {
	FILE *fp = stdout;
	const char *imagelist = getenv("MGH_DCMUNPACK_IMAGELIST");
	if (imagelist != NULL) {
		fp = fopen(imagelist, "a");
		if (!fp)
			fp = stdout;
	}
	for (int i = 0; i < nConvert; i++) {
		int indx = dcmSort[i].indx;
		mrifsStruct.dicomlst[i] = new char[strlen(nameList->str[indx]) + 1];
		memset(mrifsStruct.dicomlst[i], 0, strlen(nameList->str[indx]) + 1);
		memcpy(mrifsStruct.dicomlst[i], nameList->str[indx], strlen(nameList->str[indx]));

		// output imagelist as csv file
		fprintf(fp, "%s,%ld,%s,%s,%f,%f,%f,%f\\%f,%c,%f,%s,%s\n",
				dcmList[indx].patientName, dcmList[indx].seriesNum, dcmList[indx].studyDate, dcmList[indx].studyTime,
				dcmList[indx].TE, dcmList[indx].TR, dcmList[indx].flipAngle, dcmList[indx].xyzMM[1], dcmList[indx].xyzMM[2],
				dcmList[indx].phaseEncodingRC, dcmList[indx].pixelBandwidth, nameList->str[indx], dcmList[indx].imageType);
	}
	if (fp != stdout)
		fclose(fp);
}
#endif
