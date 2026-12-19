package mongo

import (
	"context"

	"go.mongodb.org/mongo-driver/bson"
	"go.mongodb.org/mongo-driver/mongo"
	"go.mongodb.org/mongo-driver/mongo/options"

	"github.com/michaelkleinhenz/knowpod-service/backend/internal/domain/recording"
)

// LiveRepo is the MongoDB implementation of ports.LiveRepository.
type LiveRepo struct{ c *mongo.Collection }

// NewLiveRepo builds the repository.
func NewLiveRepo(s *Store) *LiveRepo { return &LiveRepo{c: s.DB().Collection(CollLive)} }

func (r *LiveRepo) Get(ctx context.Context, deviceID, clientID string) (*recording.Live, error) {
	var l recording.Live
	if err := r.c.FindOne(ctx, bson.M{"deviceId": deviceID, "clientId": clientID}).Decode(&l); err != nil {
		return nil, mapErr(err)
	}
	return &l, nil
}

func (r *LiveRepo) Save(ctx context.Context, l *recording.Live) error {
	_, err := r.c.ReplaceOne(ctx, bson.M{"_id": l.ID}, l, options.Replace().SetUpsert(true))
	return mapErr(err)
}

func (r *LiveRepo) Delete(ctx context.Context, id string) error {
	_, err := r.c.DeleteOne(ctx, bson.M{"_id": id})
	return err
}
