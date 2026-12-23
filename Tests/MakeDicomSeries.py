"""Generate a synthetic CT with a predictable gradient along each axis."""

from pathlib import Path
import struct
import sys

from pydicom import Dataset, FileMetaDataset
from pydicom.uid import CTImageStorage, ExplicitVRLittleEndian, generate_uid


def write_series(directory):
    directory.mkdir(parents=True, exist_ok=True)
    ct = Dataset()
    ct.file_meta = FileMetaDataset()
    ct.file_meta.TransferSyntaxUID = ExplicitVRLittleEndian
    ct.SOPClassUID = CTImageStorage
    ct.StudyInstanceUID = generate_uid()
    ct.SeriesInstanceUID = generate_uid()
    ct.FrameOfReferenceUID = generate_uid()
    ct.Modality = "CT"
    ct.PatientID = "SYNTHETIC"
    ct.Rows, ct.Columns = 550, 550
    # A quarter turn makes two of the three 2D direction submatrices singular.
    ct.ImageOrientationPatient = [0, 1, 0, -1, 0, 0]
    ct.PixelSpacing = [1, 1]
    ct.SliceThickness = 1
    ct.PhotometricInterpretation = "MONOCHROME2"
    ct.SamplesPerPixel = 1
    ct.BitsAllocated = ct.BitsStored = 16
    ct.HighBit = 15
    ct.PixelRepresentation = 0
    ct.RescaleIntercept, ct.RescaleSlope = -1024, 1
    depth = 450
    # Each voxel is 100 + 2*x + 4*y + 6*z before applying RescaleIntercept.
    # Cache identical rows to avoid packing 136 million individual values.
    rows = [struct.pack(f"<{ct.Columns}H", *(100 + 2 * (x + i) for x in range(ct.Columns)))
            for i in range(2 * (ct.Rows - 1) + 3 * (depth - 1) + 1)]
    for z in range(depth):
        ct.SOPInstanceUID = generate_uid()
        ct.InstanceNumber = z + 1
        ct.ImagePositionPatient = [12, -23, 45 + z]
        ct.PixelData = b"".join(rows[3*z:3*z + 2*ct.Rows:2])
        ct.save_as(directory / f"{z:03}.dcm", enforce_file_format=True)


if __name__ == "__main__":
    write_series(Path(sys.argv[1]))
