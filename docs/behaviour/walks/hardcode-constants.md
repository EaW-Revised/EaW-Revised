# Walk: tactical GameConstants initializers

**HC-01** (debug build): loading GameConstants resets its fields before applying authored XML. The initial values of `SpacePathfindFrameDelayDelta`, `SpaceStaticObstacleAvoidanceBonusDistance`, `MinimumStoppedVsStoppedOverlapCoefficient`, `RepushDistance`, `CloseEnoughAngleForMoveStart`, and `OffMapCostPenalty` are respectively 2, 50, 0.15, 5, 45 degrees, and 5. Stock XML authors 2, 0, 0.15, 6, 180, and 20 respectively.
