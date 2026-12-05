# Walk: tactical GameConstants initializers

**HC-01** (debug build): loading GameConstants resets its fields before applying authored XML. The initial values of `SpacePathfindFrameDelayDelta`, `SpaceStaticObstacleAvoidanceBonusDistance`, `MinimumStoppedVsStoppedOverlapCoefficient`, `RepushDistance`, and `CloseEnoughAngleForMoveStart` are respectively 2, 50, 0.15, 5, and 45 degrees. Stock XML authors 2, 0, 0.15, 6, and 180 respectively.
