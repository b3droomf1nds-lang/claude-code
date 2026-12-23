# Face Scanner

An iPhone app that builds a 3D model of a face with the Face ID (TrueDepth) camera.
Everything runs on the phone. Nothing is uploaded.

- `Core/`: the engine that lines up and merges depth frames. Plain C++, millimetres.
- `App/`: the SwiftUI app (camera, voice guide, preview, saving PLY/OBJ/STL).
- `viewer/`: one web page to view, measure and line up scans.
- `Tests/`: scans a made-up head of known shape with sensor-like noise and checks the error.

Test the engine on any computer:

    clang++ -std=c++17 -O3 -pthread Core/FaceFusion.cpp Tests/synthetic.cpp -o /tmp/syn && /tmp/syn 1

GitHub Actions builds an unsigned `FaceScanner.ipa` on every push. Sideloadly signs it at install.
The test measures the merging maths only. Real scans also carry the sensor's own error,
so check the scale against a ruler.

Never commit scan files. `.gitignore` blocks them because this repository is public.
