#ifndef VIEW_H_
#define VIEW_H_

// ViewUBO of renderer/resource/View.h
struct View
{
    matrix ViewProjectionMatrix;
    matrix ViewMatrix;
    matrix ProjectionMatrix;
    matrix InvViewMatrix;
    matrix InvProjectionMatrix;
    matrix UnjitteredViewProjectionMatrix;
    matrix PrevViewProjectionMatrix;
    float near;
    float far;
};

#endif // VIEW_H_